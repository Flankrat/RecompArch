// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the system's functions keep between calls (vita_functions.cpp): blocks of memory, open files, the picture, text output.
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <string>

#include "vita_kernel.h"

namespace vita
{
struct VitaKernel::System
{
    struct Block { std::string name; uint32_t base = 0, size = 0; };
    struct File { FILE* host = nullptr; bool console = false, append = false; };
    // As the program gave it: 4 bytes a pixel (red first), pitch in pixels. base 0: nothing is shown
    struct Picture { uint32_t base = 0, pitch = 0, format = 0, width = 0, height = 0; };

    ~System()
    {
        for (auto& [id, f] : files)
            if (f.host) std::fclose(f.host);
    }
    void Say(const std::string& text) { if (say) say(text); }

    std::function<void(const std::string&)> say;        // text the program or the system writes to the console
    std::function<void(const Picture&)> show;           // a new picture is to be shown
    std::string gameFolder, dataFolder;                 // app0: and everything else. Empty: no such files
    std::map<int, Block> blocks;
    std::map<int, File> files;
    Picture picture;
    int nextId = 0x101, nextFile = 3;
};
}   // namespace vita
