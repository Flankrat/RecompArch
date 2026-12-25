// SPDX-License-Identifier: GPL-3.0-or-later
//
// Plays a PlayStation 2 program through the console family's library exactly as the program does (runtime/family/family.h), with a host of
// its own instead of a window: pictures and sound are folded into one number each and can be written to files, buttons follow a list. Two
// runs with the same list must give the same numbers: interpreted or compiled, on Windows or Linux, paused in between or not.
//
//   recomparch_ps2_family_test [LIBRARY]     its own checks (own_test.cpp), with the library beside this program or the one given
//   recomparch_ps2_family_test LIBRARY --own-programs FOLDER    only writes the programs of these checks; tools/ps2/build_library.py translates them
//   recomparch_ps2_family_test LIBRARY --own-code FOLDER        the checks with the programs' translated code from there (<name>.dll or .so)
//   recomparch_ps2_family_test LIBRARY PROGRAM.ELF [--code LIB] [--saves FOLDER] [--press 90:1000,95:0] [--pictures N] [--pause-at N]
//       [--reset-at N] [--wav OUT.wav] [--picture OUT.ppm] [--log] [--ends]
//
//   --press     half picture:buttons (hexadecimal, an Xbox 360 pad's bits as the host gives them: 1000 A, 10 Start, 1 up ...), held until the next
//   --pictures  stops the program after so many half pictures (60 a second); without it, it runs until it ends by itself
//   --ends      the program must end by itself: exit code 1 if it had to be stopped
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "family/family.h"
#include "own_test.h"
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace
{
std::string g_saves = ".", g_wav, g_picture;
std::vector<std::pair<uint64_t, uint16_t>> g_press;
std::atomic<uint64_t> g_pictures{0}, g_blocks{0};
uint64_t g_limit = 0, g_loud = 0, g_rumbles = 0;
uint64_t g_picture_fold = 0xCBF29CE484222325ull, g_sound_fold = 0xCBF29CE484222325ull;
uint32_t g_width = 0, g_height = 0;
std::vector<uint32_t> g_last;
std::vector<int16_t> g_sound;
bool g_log = false;
int g_notices = 0;

bool Over() { return g_limit && g_pictures >= g_limit; }
void Fold(uint64_t& f, uint64_t v) { f = (f ^ v) * 0x100000001B3ull; }

int Path(const RaHost*, RaPathKind, char* out, size_t size) { return std::snprintf(out, size, "%s", g_saves.c_str()) < (int)size ? RA_OK : RA_ERR_ARGS; }
const char* Setting(const RaHost*, const char*) { return nullptr; }
int Present(const RaHost*, const RaFrame* f)
{
    if (Over())
        return RA_OK;
    g_width = f->width, g_height = f->height;
    g_last.resize((size_t)f->width * f->height);
    for (uint32_t y = 0; y < f->height; y++)
        std::memcpy(&g_last[(size_t)y * f->width], (const uint8_t*)f->pixels + (size_t)y * f->pitch, (size_t)f->width * 4);
    Fold(g_picture_fold, (uint64_t)f->width << 32 | f->height);
    for (const uint32_t v : g_last)
        Fold(g_picture_fold, v);
    g_pictures++;
    return RA_OK;
}
int Target(const RaHost*, RaFrameTarget* t) { return t->width = 640, t->height = 480, RA_OK; }
int Push(const RaHost*, const RaAudioBlock* b)
{
    if (Over())
        return RA_OK;
    const int16_t* const s = (const int16_t*)b->samples;
    bool loud = false;
    for (uint32_t n = 0; n < b->frames * b->channels; n++)
        Fold(g_sound_fold, (uint16_t)s[n]), loud |= s[n] != 0;
    g_blocks++, g_loud += loud;
    if (!g_wav.empty() && g_sound.size() < 48000u * 2 * 600) // (at most ten minutes)
        g_sound.insert(g_sound.end(), s, s + b->frames * b->channels);
    return RA_OK;
}
int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    out->connected = port == 0;
    for (const auto& [at, buttons] : g_press)
        if (port == 0 && g_pictures >= at)
            out->buttons = buttons;
    return RA_OK;
}
int Rumble(const RaHost*, uint32_t, uint16_t low, uint16_t high) { return g_rumbles += low || high, RA_OK; }
void Log(const RaHost*, RaLogLevel level, const char* category, const char* text)
{
    if (g_log || level >= RA_LOG_WARN)
        std::printf("  [%s] %s\n", category ? category : "", text), std::fflush(stdout);
}
void Notice(const RaHost*, RaNoticeKind, const char* title, const char* text) { g_notices++, std::printf("  NOTICE %s: %s\n", title, text); }

void WriteFiles()
{
    if (!g_wav.empty())
    {
        std::ofstream out(g_wav, std::ios::binary);
        const uint32_t bytes = (uint32_t)(g_sound.size() * 2);
        const uint32_t head[] = {0x46464952, bytes + 36, 0x45564157, 0x20746D66, 16, 2u << 16 | 1, 48000, 192000, 16u << 16 | 4, 0x61746164, bytes};
        out.write((const char*)head, sizeof head).write((const char*)g_sound.data(), bytes);
    }
    if (!g_picture.empty())
    {
        std::ofstream out(g_picture, std::ios::binary);
        out << "P6\n" << g_width << ' ' << g_height << "\n255\n";
        for (const uint32_t v : g_last)
            out.put((char)(v >> 16)).put((char)(v >> 8)).put((char)v);
    }
}
RaFamilyGetFn Load(const char* file)
{
#if defined(_WIN32)
    const HMODULE m = LoadLibraryA(file);
    return m ? reinterpret_cast<RaFamilyGetFn>(reinterpret_cast<void*>(GetProcAddress(m, RA_FAMILY_GET_NAME))) : nullptr;
#else
    void* const m = dlopen(file, RTLD_NOW);
    if (!m)
        std::printf("%s\n", dlerror());
    return m ? reinterpret_cast<RaFamilyGetFn>(dlsym(m, RA_FAMILY_GET_NAME)) : nullptr;
#endif
}
void ReadPresses(const char* p)
{
    while (*p)
    {
        char* next;
        const uint64_t at = std::strtoull(p, &next, 10);
        const unsigned long buttons = *next == ':' ? std::strtoul(next + 1, &next, 16) : 0;
        g_press.push_back({at, (uint16_t)buttons});
        p = *next == ',' ? next + 1 : "";
    }
}
} // namespace

int main(int argc, char** argv)
{
    const std::string own_how = argc == 4 ? argv[2] : "";
    const bool own_write = own_how == "--own-programs", own_code = own_how == "--own-code";
    if (own_write || own_code || (argc < 3 && (argc < 2 || argv[1][0] != '-')))
    {
#if defined(_WIN32)
        const char* const name = "recomparch_ps2.dll";
#else
        const char* const name = "librecomparch_ps2.so";
#endif
        const std::string library = argc >= 2 ? argv[1] : std::filesystem::absolute(std::filesystem::path(argv[0]).parent_path() / name).string();
        const RaFamilyGetFn own = Load(library.c_str());
        const RaFamily* const family = own ? own(RA_FAMILY_ABI) : nullptr;
        return family ? OwnTests(family, std::filesystem::absolute(argv[0]).string(), library, own_write || own_code ? argv[3] : "", own_write) : (std::printf("%s can't be loaded\n", library.c_str()), 2);
    }
    std::string code;
    uint64_t pause_at = 0, reset_at = 0;
    bool ends = false, wrong = argc < 3;
    for (int n = 3; n < argc; n++)
    {
        const std::string a = argv[n];
        if (a == "--log") { g_log = true; continue; }
        if (a == "--ends") { ends = true; continue; }
        const char* const v = n + 1 < argc ? argv[++n] : "";
        if (a == "--code") code = v;
        else if (a == "--saves") g_saves = v;
        else if (a == "--pictures") g_limit = std::strtoull(v, nullptr, 10);
        else if (a == "--pause-at") pause_at = std::strtoull(v, nullptr, 10);
        else if (a == "--reset-at") reset_at = std::strtoull(v, nullptr, 10);
        else if (a == "--wav") g_wav = v;
        else if (a == "--picture") g_picture = v;
        else if (a == "--press") ReadPresses(v);
        else wrong = true;
    }
    if (wrong)
        return std::printf("usage: recomparch_ps2_family_test [LIBRARY]   (its own checks)\n       recomparch_ps2_family_test LIBRARY PROGRAM.ELF [--code LIB] [--saves FOLDER] [--press 90:1000,95:0]\n"
                           "       [--pictures N] [--pause-at N] [--reset-at N] [--wav OUT.wav] [--picture OUT.ppm] [--log] [--ends]\n"), 2;
    const RaFamilyGetFn get = Load(argv[1]);
    const RaFamily* const family = get ? get(RA_FAMILY_ABI) : nullptr;
    if (!family)
        return std::printf("%s can't be loaded\n", argv[1]), 2;
    std::error_code ec;
    std::filesystem::create_directories(g_saves, ec);
    RaHost host{};
    host.struct_size = sizeof host, host.abi = RA_FAMILY_ABI;
    host.path = Path, host.setting = Setting, host.present = Present, host.frame_target = Target, host.audio_push = Push;
    host.pad = Pad, host.rumble = Rumble, host.log = Log, host.notice = Notice;
    RaGameInfo info{};
    info.struct_size = sizeof info;
    info.game_id = "", info.console = "ps2", info.core = "", info.install_dir = "", info.disc_image = argv[2], info.game_code_lib = code.c_str();
    char why[500] = "";
    RaGame* const game = family->probe(&host, &info) ? family->open(&host, &info, why, sizeof why) : nullptr;
    if (!game)
        return std::printf("not opened: %s\n", why), 1;
    std::atomic<bool> over{false};
    int bad = 0;
    std::thread hand([&] { // the player's hand: pause, reset, stop
        while (!over)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (pause_at && g_pictures >= pause_at)
            {
                pause_at = 0;
                family->pause(game, 1);
                const uint64_t was = g_pictures, blocks = g_blocks;
                std::this_thread::sleep_for(std::chrono::milliseconds(700));
                const bool still = family->state(game) == RA_STATE_PAUSED && g_pictures == was && g_blocks == blocks;
                std::printf("paused at %llu: %s\n", (unsigned long long)was, still ? "stands still" : "GOES ON"), bad += !still;
                family->pause(game, 0);
            }
            if (reset_at && g_pictures >= reset_at)
                reset_at = 0, family->reset(game);
            if (Over())
            {
                if (family->stop(game) != RA_OK)
                    std::printf("DOESN'T STOP\n"), bad++;
                break;
            }
        }
    });
    const auto begin = std::chrono::steady_clock::now();
    const int result = family->start(game);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    over = true;
    hand.join();
    WriteFiles();
    std::printf("pictures %llu, %016llx, the last one %u x %u\n", (unsigned long long)g_pictures, (unsigned long long)g_picture_fold, g_width, g_height);
    std::printf("sound %llu blocks, %llu not silent, %016llx\n", (unsigned long long)g_blocks, (unsigned long long)g_loud, (unsigned long long)g_sound_fold);
    std::printf("result %d, %d notices, motors %llu times\n", result, g_notices, (unsigned long long)g_rumbles);
    std::printf("time: %.1f s, %.1f half pictures a second\n", seconds, seconds > 0 ? (double)g_pictures / seconds : 0.0); // (not to be compared)
    if (ends && Over())
        std::printf("STOPPED, it didn't end by itself\n"), bad++;
    return result != RA_OK || g_notices || bad ? 1 : 0;
}
