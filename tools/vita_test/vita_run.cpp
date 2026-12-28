// SPDX-License-Identifier: GPL-3.0-or-later
// Runs a game recompiled by tools/vita/recompile.py without a window: its text goes to the console, and at its end one line
// says how it ended, a sum over the pictures, and a sum over every decision which thread ran when. If it made sound, a line with
// a sum over that comes before it.
//
//   vita_run [--draws yes] [--card yes] [--font FILE] [--input FILE] [--picture OUT.ppm] MEMORY-FOLDER [GAME-FOLDER [DATA-FOLDER]]
// exit code: 0 if the program ended by itself, 3 at an address where it has no memory. --picture: the last picture, to look at (a name
// ending in .bin: its words as they are). --draws: a line for every scene and
// draw of the graphics library, when the graphics processor gets to it. --card: scenes are drawn with the PC's graphics card (only when built with VITA_CARD);
// what it leaves out is said once, and exit code 4 means that there is no card to draw with
//
// Each picture is added when it is taken away or replaced, and the last one at the end. FILE plays the player, a line each:
//   pad N BUTTONS [LX LY RX RY]          from beat N of the screen on (59.94 a second). BUTTONS in hex, SCE_CTRL_ bits
//   touch N SURFACE [ID FORCE X Y]...    0 the screen, 1 the back
//   clock N                              the date stands still, N seconds after 1970 (UTC)
//   zone N                               the player's time zone, minutes ahead of UTC
//   end N                                the program is ended the first time it looks at a touch surface at N or later
//   stop N                               it is ended at beat N, whatever it does. Files that are open then are left as they were
//   picture N FILE                       the picture as it is at beat N, into FILE (a PPM)
//   looks                                N counts the program's looks instead (at the buttons; at both surfaces together), and the picture
//                                        is added at every look at the buttons or the screen: for comparing with a run that has no clock
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#endif

#include "vita/kernel/vita_kernel.h"
#include "vita/kernel/vita_gxm.h"
#include "vita/kernel/vita_system.h"
#ifdef VITA_CARD
#include "vita/gpu/vita_card.h"
#endif

extern const VitaGame vita_game;
extern const ArmModule vita_program;

namespace
{
using System = vita::VitaKernel::System;

struct Player
{
    std::map<uint64_t, System::Pad> pads;
    std::map<uint64_t, std::vector<System::Touch>> touches[2];
    uint64_t end = ~0ull, stop = ~0ull, date = 0, padLooks = 0, touchLooks = 0;
    std::map<uint64_t, std::string> pictures;
    bool looks = false;
    int zone = 0;

    bool Read(const char* path)
    {
        std::ifstream in(path);
        if (!in) return false;
        for (std::string line; std::getline(in, line);)
        {
            std::istringstream words(line);
            std::string what;
            uint64_t n = 0;
            if (!(words >> what) || what[0] == '#') continue;
            if (what == "looks") { looks = true; continue; }
            if (what == "zone")
            {
                if (!(words >> zone)) return false;
                continue;
            }
            if (!(words >> n)) return false;
            if (what == "end") end = n;
            else if (what == "stop") stop = n;
            else if (what == "picture")
            {
                if (!(words >> pictures[n])) return false;
            }
            else if (what == "clock") date = n;
            else if (what == "pad")
            {
                System::Pad p;
                int at[4] = {128, 128, 128, 128};
                if (!(words >> std::hex >> p.buttons >> std::dec)) return false;
                for (int& v : at)
                    if (!(words >> v)) break;
                p.lx = (uint8_t)at[0], p.ly = (uint8_t)at[1], p.rx = (uint8_t)at[2], p.ry = (uint8_t)at[3];
                pads[n] = p;
            }
            else if (what == "touch")
            {
                unsigned surface;
                if (!(words >> surface) || surface > 1) return false;
                auto& list = touches[surface][n];
                for (int id, force, x, y; words >> id >> force >> x >> y;) list.push_back({(uint8_t)id, (uint8_t)force, (int16_t)x, (int16_t)y});
            }
            else return false;
        }
        return true;
    }
    template <class T> static T At(const std::map<uint64_t, T>& list, uint64_t n)
    {
        const auto it = list.upper_bound(n);
        return it == list.begin() ? T{} : std::prev(it)->second;
    }
};

// The program touched an address where it has no memory: say which, and which thread, and end. (Not a fault of the program: false)
vita::VitaKernel* g_kernel;
bool Report(const void* at)
{
    const uint64_t address = (uint64_t)((const uint8_t*)at - g_kernel->memory.Base());
    if (address >> 32) return false;
    std::printf("\n[stopped: no memory at %08x (thread %s)]\n", (unsigned)address, g_kernel->Current().name.c_str());
    std::fflush(stdout);
    std::_Exit(3);
}
#ifdef _WIN32
LONG WINAPI OnFault(EXCEPTION_POINTERS* e)
{
    if (e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) Report((const void*)e->ExceptionRecord->ExceptionInformation[1]);
    return EXCEPTION_CONTINUE_SEARCH;
}
void WatchFaults() { SetUnhandledExceptionFilter(OnFault); }
#else
void OnFault(int number, siginfo_t* info, void*)
{
    Report(info->si_addr);
    std::signal(number, SIG_DFL);
}
void WatchFaults()
{
    struct sigaction a{};
    a.sa_sigaction = OnFault;
    a.sa_flags = SA_SIGINFO;
    for (const int n : {SIGSEGV, SIGBUS}) sigaction(n, &a, nullptr);
}
#endif
void Tell(const vita::VitaGraphics& g, const vita::VitaGraphics::Scene& s)
{
    std::printf("[scene to %ux%u, color %x %x every %u, depth %x, %zu draws]\n", s.xMost + 1, s.yMost + 1, s.colorSurface[0], s.colorSurface[1], s.colorSurface[4], s.depthSurface[0], s.draws.size());
    for (const auto& d : s.draws)
    {
        const auto *v = g.FindProgram(d.state.program[0]), *f = g.FindProgram(d.state.program[1]);
        std::printf("[draw %x: %u times %u from %u, %s, %zu attributes, %zu streams, stream %x, blend %x", d.shape, d.count, d.instances, d.firstVertex, d.indexFormat ? "wide" : "short", v ? v->attributes.size() / 2 : 0, v ? v->streams.size() : 0,
                    d.state.streams[0], f && f->blends ? f->blend : 0);
        std::printf(", depth %x %x, cull %x, texture %x, view", d.state.depthFunc[0], d.state.depthWrite[0], d.state.cull, d.state.textures[1][0][2]);
        for (const float x : d.state.viewport) std::printf(" %g", x);
        std::printf(", clip %u %u %u %u, uniforms", d.state.clip[1], d.state.clip[2], d.state.clip[3], d.state.clip[4]);
        for (const auto& u : d.uniforms)
            for (const uint32_t w : u) std::printf(" %x", w);
        std::printf("]\n");
    }
}
void Add(uint32_t& sum, uint32_t word) { sum = (sum ^ word) * 0x01000193u; }
}   // namespace

int main(int argc, char** argv)
{
    Player player;
    const char *pictureFile = nullptr, *font = "";
    bool draws = false, card = false;
    while (argc > 2 && argv[1][0] == '-')
    {
        if (!std::strcmp(argv[1], "--picture")) pictureFile = argv[2];
        else if (!std::strcmp(argv[1], "--draws")) draws = true;
        else if (!std::strcmp(argv[1], "--card")) card = true;
        else if (!std::strcmp(argv[1], "--font")) font = argv[2];
        else if (std::strcmp(argv[1], "--input") || !player.Read(argv[2])) return std::fprintf(stderr, "can't read %s %s\n", argv[1], argv[2]), 2;
        argc -= 2;
        argv += 2;
    }
    if (argc < 2) return std::fprintf(stderr, "usage: vita_run [--input FILE] [--picture OUT.ppm] MEMORY-FOLDER [GAME-FOLDER [DATA-FOLDER]]\n"), 2;
    vita::VitaKernel kernel(vita_game, vita_program);
    g_kernel = &kernel;
    WatchFaults();
    System& sys = kernel.Sys();
    uint32_t pictures = 0x811C9DC5u, sounds = pictures, blocks = 0;
    System::Picture last;
    std::string shown;          // the same as red, green and blue, for --picture
    const bool words = pictureFile && std::string(pictureFile).ends_with(".bin");
    const auto look = [&](const System::Picture& p)
    {
        if (!p.base) return;
        last = p;
        shown.clear();
        for (uint32_t y = 0; y < p.height; y++)
            for (uint32_t x = 0; x < p.width; x++)
            {
                const uint32_t point = kernel.memory.Read<uint32_t>(p.base + 4 * (y * p.pitch + x));
                Add(pictures, point);
                if (pictureFile) shown.append({(char)point, (char)(point >> 8), (char)(point >> 16), (char)(point >> 24)}, 0, words ? 4 : 3);
            }
    };
    sys.say = [](const std::string& text) { std::fwrite(text.data(), 1, text.size(), stdout); };
    sys.gone = look;
    sys.pad = [&](uint64_t beat)
    {
        if (player.looks) look(sys.picture);
        return Player::At(player.pads, player.looks ? player.padLooks++ : beat);
    };
    sys.touch = [&](int surface, uint64_t beat)
    {
        if (player.looks && !surface) look(sys.picture);
        const uint64_t n = player.looks ? player.touchLooks++ : beat;
        if (n >= player.end) kernel.ExitProcess(0);
        return Player::At(player.touches[surface], n);
    };
    sys.play = [&](int, const System::Sound& s, const int16_t* samples)
    {
        blocks++;
        for (const int v : s.volume) Add(sounds, (uint32_t)v);
        for (uint32_t i = 0; i < s.frames * (uint32_t)s.channels; i += 2)
        {
            uint32_t two;
            std::memcpy(&two, samples + i, 4);
            Add(sounds, two);
        }
    };
#ifdef VITA_CARD
    vita::VitaCard drawer;
    if (std::string what; card)
    {
        drawer.missing = [](const std::string& text) { std::printf("[card: %s]\n", text.c_str()); };
        const bool there = drawer.Start(what);
        std::fprintf(stderr, "card: %s\n", what.c_str());
        if (!there) return 4;
    }
#else
    if (card) return std::fprintf(stderr, "built without the graphics card\n"), 4;
#endif
    if (draws || card)
        sys.graphics->draw = [&](const vita::VitaGraphics::Scene& s)
        {
            if (draws) Tell(*sys.graphics, s);
#ifdef VITA_CARD
            if (card) drawer.Draw(kernel.memory, *sys.graphics, s);
#endif
        };
    if (player.stop != ~0ull || !player.pictures.empty())
        sys.pace = [&](uint64_t clock)
        {
            const uint64_t beat = clock / vita::VitaKernel::kBeat;
            const System::Picture& p = sys.picture;
            if (const auto it = player.pictures.find(beat); it != player.pictures.end() && p.base)
                if (FILE* const f = std::fopen(it->second.c_str(), "wb"))
                {
                    std::fprintf(f, "P6 %u %u 255\n", p.width, p.height);
                    for (uint32_t y = 0; y < p.height; y++)
                        for (uint32_t x = 0; x < p.width; x++)
                        {
                            const uint32_t point = kernel.memory.Read<uint32_t>(p.base + 4 * (y * p.pitch + x));
                            std::fwrite(&point, 1, 3, f);
                        }
                    std::fclose(f);
                }
            return beat < player.stop;
        };
    if (player.date) sys.clock = [&] { return player.date * 1000000; };
    sys.zone = player.zone;
    sys.fontFile = font;
    if (argc > 2) sys.gameFolder = argv[2];
    if (argc > 3) sys.dataFolder = argv[3];
    const auto end = kernel.Load(argv[1]) ? kernel.Run() : vita::VitaKernel::End::NoMemory;
    look(sys.picture);
    sys.EndFiles(end == vita::VitaKernel::End::Exited, end == vita::VitaKernel::End::Exited);
    if (FILE* f = pictureFile ? std::fopen(pictureFile, "wb") : nullptr)
    {
        if (!words) std::fprintf(f, "P6 %u %u 255\n", last.width, last.height);
        std::fwrite(shown.data(), 1, shown.size(), f);
        std::fclose(f);
    }
    if (blocks) std::printf("\n[sound: %u blocks, %08x]", blocks, sounds);
    std::printf("\n[end: code %d, %ux%u picture %08x, %llu switches, order %016llx, %llu us]\n", kernel.ExitCode(), last.width, last.height, pictures,
                (unsigned long long)kernel.Switches(), (unsigned long long)kernel.Hash(), (unsigned long long)kernel.Now());
    if (!kernel.Problem().empty()) std::printf("[stopped: %s]\n", kernel.Problem().c_str());
    return end != vita::VitaKernel::End::Exited && end != vita::VitaKernel::End::HostStop;
}
