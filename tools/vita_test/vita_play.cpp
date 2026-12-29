// SPDX-License-Identifier: GPL-3.0-or-later
// Plays a game with the family's library as the hub does (runtime/family/family.h), but without a window: for tests of the whole way.
//
//   vita_play FAMILY-LIBRARY GAME.vpk GAME-LIBRARY FOLDER [SCRIPT]
//
// FOLDER gets saves/ and missed_code.txt. SCRIPT, a line each, in the order they happen; N counts pictures from the first one on:
//   pad N BUTTONS [LT RT LX LY RX RY]    from picture N on: XInput's bits in hex; triggers 0 to 255, sticks -32768 to 32767, up positive
//   touch N X Y                          a finger on the picture, -1 to 1, up positive. touch N off: none any more
//   picture N FILE                       that picture, as a PPM
//   pause N MILLISECONDS                 paused for so long; no picture may come meanwhile
//   said WORDS                           waits until the program has said a line with these words (at most a minute); the lines after this one
//                                        count their N from there. (On a busy PC a program may not have got so far by a picture that is counted
//                                        from the first one.) One such line in a script
//   tell N                               prints "told" at picture N, for whoever ends this program from outside then
//   stop N [MICROSECONDS]                stop, so long after picture N
// At the end a line: how it ended, pictures, sound and how much of it wasn't silent. Exit code 0: it went as asked. 1: open() refused (its sentence
// is printed). 4: stop() took too long, or a picture came while it was paused
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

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
std::mutex s_lock;
RaPad s_pad{};
bool s_touched = false, s_paused = false, s_wrong = false;
float s_x = 0, s_y = 0;
std::atomic<uint32_t> s_pictures{0};
uint64_t s_frames = 0, s_loud = 0;
uint32_t s_sum = 0x811C9DC5u;
std::string s_folder;
std::map<uint32_t, std::string> s_files;
std::string s_words;                    // what `said` waits for, under s_lock
std::atomic<bool> s_heard{false};

int Path(const RaHost*, RaPathKind kind, char* out, size_t size)
{
    const std::string folder = kind == RA_PATH_SAVES ? s_folder + "/saves" : s_folder;
    std::filesystem::create_directories(folder);
    return std::snprintf(out, size, "%s", folder.c_str()) < (int)size ? RA_OK : RA_ERR_ARGS;
}
const char* Setting(const RaHost*, const char*) { return nullptr; }
int Present(const RaHost*, const RaFrame* f)
{
    const std::lock_guard lock(s_lock);
    if (s_paused) s_wrong = true;
    const uint32_t n = s_pictures;
    if (const auto it = s_files.find(n); it != s_files.end())
    {
        std::ofstream out(it->second, std::ios::binary);
        out << "P6 " << f->width << " " << f->height << " 255\n";
        for (uint32_t y = 0; y < f->height; y++)
            for (uint32_t x = 0; x < f->width; x++)
            {
                const uint8_t* p = (const uint8_t*)f->pixels + (size_t)y * f->pitch + 4 * (size_t)x;
                out.put((char)p[2]).put((char)p[1]).put((char)p[0]);
            }
    }
    s_pictures = n + 1;
    return RA_OK;
}
int Target(const RaHost*, RaFrameTarget* t) { t->width = 960, t->height = 544; return RA_OK; }
int Audio(const RaHost*, const RaAudioBlock* b)
{
    const std::lock_guard lock(s_lock);
    s_frames += b->frames;
    for (uint32_t i = 0; i < b->frames * b->channels; i++)
        if (const int16_t v = ((const int16_t*)b->samples)[i]) s_loud++, s_sum = (s_sum ^ (uint16_t)v) * 0x01000193u;
    return RA_OK;
}
int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    const std::lock_guard lock(s_lock);
    const uint32_t size = out->struct_size;
    *out = s_pad;
    out->struct_size = size, out->connected = port == 0;
    return RA_OK;
}
int Rumble(const RaHost*, uint32_t, uint16_t, uint16_t) { return RA_OK; }
int Pointer(const RaHost*, uint32_t, RaPointer* out)
{
    const std::lock_guard lock(s_lock);
    out->valid = 1, out->x = s_x, out->y = s_y, out->buttons = s_touched;
    return RA_OK;
}
int Body(const RaHost*, RaBodyFrame*) { return RA_ERR_UNSUPPORTED; }
float Action(const RaHost*, const char*) { return 0; }
void Log(const RaHost*, RaLogLevel, const char*, const char* text)
{
    std::printf("%s\n", text);
    std::fflush(stdout);
    const std::lock_guard lock(s_lock);
    if (!s_words.empty() && std::strstr(text, s_words.c_str())) s_heard = true;
}
void Note(const RaHost*, const char*, const char*) {}
void Notice(const RaHost*, RaNoticeKind, const char* title, const char* text) { std::printf("notice: %s: %s\n", title, text); std::fflush(stdout); }
}   // namespace

int main(int argc, char** argv)
{
    if (argc < 5) return std::fprintf(stderr, "usage: vita_play FAMILY-LIBRARY GAME.vpk GAME-LIBRARY FOLDER [SCRIPT]\n"), 2;
    s_folder = argv[4];
#ifdef _WIN32
    const HMODULE library = LoadLibraryA(std::filesystem::absolute(argv[1]).string().c_str());
    const auto get = reinterpret_cast<RaFamilyGetFn>(reinterpret_cast<void*>(library ? GetProcAddress(library, RA_FAMILY_GET_NAME) : nullptr));
#else
    void* const library = dlopen(std::filesystem::absolute(argv[1]).c_str(), RTLD_NOW | RTLD_LOCAL);
    const auto get = reinterpret_cast<RaFamilyGetFn>(library ? dlsym(library, RA_FAMILY_GET_NAME) : nullptr);
    if (!library) std::fprintf(stderr, "%s\n", dlerror());
#endif
    const RaFamily* const family = get ? get(RA_FAMILY_ABI) : nullptr;
    if (!family || get(RA_FAMILY_ABI + 1)) return std::fprintf(stderr, "no family in %s\n", argv[1]), 2;
    RaHost host{};
    host.struct_size = offsetof(RaHost, motion_tick), host.abi = RA_FAMILY_ABI;
    host.path = Path, host.setting = Setting, host.present = Present, host.frame_target = Target, host.audio_push = Audio, host.pad = Pad, host.rumble = Rumble;
    host.pointer = Pointer, host.body = Body, host.action = Action, host.log = Log, host.crash_note = Note, host.notice = Notice;
    RaGameInfo info{};
    info.struct_size = sizeof info;
    info.game_id = "VITA00000000", info.console = "vita", info.core = "core_vita", info.install_dir = "", info.disc_image = argv[2], info.game_code_lib = argv[3];
    if (!family->probe(&host, &info)) return std::fprintf(stderr, "the family doesn't want it\n"), 2;
    char error[1024] = "";
    RaGame* const game = family->open(&host, &info, error, sizeof error);
    if (!game) return std::printf("refused: %s\n", error), 1;

    std::atomic<bool> over{false};
    static std::atomic<int> code{0};
    static std::atomic<int64_t> asked{0};           // when stop() was called
    static const auto now = [] { return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    std::ifstream script(argc > 5 ? argv[5] : "");
    std::string all((std::istreambuf_iterator<char>(script)), {});
    {
        std::istringstream lines(all);
        for (std::string line; std::getline(lines, line);)
        {
            std::istringstream words(line);
            std::string what, file;
            uint32_t n;
            if (line.starts_with("said ")) s_words = line.substr(5);
            else if (words >> what >> n >> file && what == "picture") s_files[n] = file;
        }
    }
    std::thread player([&]
    {
        std::istringstream lines(all);
        uint32_t from = 0;
        for (std::string line; std::getline(lines, line);)
        {
            std::istringstream words(line);
            std::string what;
            uint32_t n = 0;
            if (line.starts_with("said "))
            {
                for (const int64_t began = now(); !s_heard && !over && now() - began < 60000;) std::this_thread::sleep_for(std::chrono::microseconds(200));
                if (!s_heard && !over) std::printf("the program never said it\n"), code = 4;
                from = s_pictures;
                continue;
            }
            if (!(words >> what >> n)) continue;
            n += from;
            while (s_pictures <= n && !over) std::this_thread::sleep_for(std::chrono::microseconds(200));
            if (over) return;
            if (what == "pad")
            {
                unsigned buttons = 0;
                int v[6] = {};
                words >> std::hex >> buttons >> std::dec;
                for (int& x : v)
                    if (!(words >> x)) break;
                const std::lock_guard lock(s_lock);
                s_pad.buttons = (uint16_t)buttons, s_pad.lt = (uint8_t)v[0], s_pad.rt = (uint8_t)v[1];
                s_pad.lx = (int16_t)v[2], s_pad.ly = (int16_t)v[3], s_pad.rx = (int16_t)v[4], s_pad.ry = (int16_t)v[5];
            }
            else if (what == "touch")
            {
                float x, y;
                const bool on = (bool)(words >> x >> y);
                const std::lock_guard lock(s_lock);
                if ((s_touched = on)) s_x = x, s_y = y;
            }
            else if (what == "pause")
            {
                int ms = 0;
                words >> ms;
                family->pause(game, 1);
                std::this_thread::sleep_for(std::chrono::milliseconds(100));        // (the picture on its way may still come)
                { const std::lock_guard lock(s_lock); s_paused = true; }
                if (family->state(game) != RA_STATE_PAUSED) code = 4;
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                { const std::lock_guard lock(s_lock); s_paused = false; }
                family->pause(game, 0);
            }
            else if (what == "tell") std::printf("told\n"), std::fflush(stdout);
            else if (what == "stop")
            {
                int us = 0;
                words >> us;
                std::this_thread::sleep_for(std::chrono::microseconds(us));
                asked = now();
                if (family->stop(game) != RA_OK) std::printf("stop() took too long\n"), std::fflush(stdout), code = 4;
                return;
            }
        }
    });
    const int result = family->start(game);
    // (from here on as runtime/main.cpp: the process ends right after start(), whatever stop() is still doing)
    over = true;
    player.detach();
    if (asked) std::printf("stopped in %d ms\n", (int)(now() - asked));
    std::printf("[end: %d, %u pictures, sound %.1f s, %llu loud, %08x]\n", result, s_pictures.load(), (double)s_frames / 48000, (unsigned long long)s_loud, s_sum);
    std::fflush(stdout);
    std::_Exit(result != RA_OK ? 3 : s_wrong ? 4 : code.load());
}
