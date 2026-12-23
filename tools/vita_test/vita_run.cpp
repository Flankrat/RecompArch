// SPDX-License-Identifier: GPL-3.0-or-later
// Runs a game recompiled by tools/vita/recompile.py without a window: its text goes to the console, and at its end one line
// says how it ended, a sum over the last picture, and a sum over every decision which thread ran when.
//
//   vita_run MEMORY-FOLDER [GAME-FOLDER [DATA-FOLDER]]        exit code: 0 if the program ended by itself
#include <cstdio>

#include "vita/kernel/vita_kernel.h"
#include "vita/kernel/vita_system.h"

extern const VitaGame vita_game;
extern const ArmModule vita_program;

int main(int argc, char** argv)
{
    if (argc < 2) return std::fprintf(stderr, "usage: vita_run MEMORY-FOLDER [GAME-FOLDER [DATA-FOLDER]]\n"), 2;
    vita::VitaKernel kernel(vita_game, vita_program);
    kernel.Sys().say = [](const std::string& text) { std::fwrite(text.data(), 1, text.size(), stdout); };
    if (argc > 2) kernel.Sys().gameFolder = argv[2];
    if (argc > 3) kernel.Sys().dataFolder = argv[3];
    const auto end = kernel.Load(argv[1]) ? kernel.Run() : vita::VitaKernel::End::NoMemory;
    uint32_t sum = 0x811C9DC5u;
    const auto& p = kernel.Sys().picture;
    if (p.base)
        for (uint32_t y = 0; y < p.height; y++)
            for (uint32_t x = 0; x < p.width; x++) sum = (sum ^ kernel.memory.Read<uint32_t>(p.base + 4 * (y * p.pitch + x))) * 0x01000193u;
    std::printf("\n[end: code %d, %ux%u picture %08x, %llu switches, order %016llx, %llu us]\n", kernel.ExitCode(), p.width, p.height, sum,
                (unsigned long long)kernel.Switches(), (unsigned long long)kernel.Hash(), (unsigned long long)kernel.Now());
    if (!kernel.Problem().empty()) std::printf("[stopped: %s]\n", kernel.Problem().c_str());
    return end != vita::VitaKernel::End::Exited;
}
