// SPDX-License-Identifier: GPL-3.0-or-later
// The console's own fonts, which a program asks for with OSGetSharedData: standard, Chinese, Korean, Taiwanese. All four are
// one free font here (Rounded M+ 1c, cmake/cafe.cmake), a plain TrueType file in the memory the console shares between its
// programs. Many games write everything with it and don't ask whether they got one. What the call takes and answers is as in
// Cemu (coreinit.cpp); written new. The font has no picture for the console's own symbols (its buttons).
#include <fstream>
#include <string>
#include <utility>

#include "cafe_base.h"
#include "cafe_life.h"

#include "../platform/utf8_path.h"

namespace cafe
{
namespace
{
constexpr uint32 kShared = 0xF8000000, kRoom = 0x02000000, kFonts = 4;     // (cafe_loader.cpp maps that area)
uint32 s_size;
bool s_told;                         // that there is no font, to a game that wanted one

sint32 OSGetSharedData(uint32 which, uint32, uint32be* at, uint32be* size)
{
    const bool there = which < kFonts && s_size;
    if (!s_size && !std::exchange(s_told, true)) LOG_WARN("the game wants the console's font, which is missing here (console_files/wiiu/shared_font.ttf): it shows no text, or stops");
    if (at) *at = there ? kShared : 0;
    if (size) *size = there ? s_size : 0;
    return there;
}
}

void InitializeSharedFonts(const std::string& file)
{
    s_size = 0;
    if (std::ifstream f; !file.empty() && (f.open(PathFromUtf8(file), std::ios::binary), f))
    {
        f.read((char*)memory_base + kShared, kRoom);
        if (f.eof()) s_size = (uint32)f.gcount();        // (a file that fills the whole area is no font of ours)
    }
    s_told = false;
    cafeExportRegister("coreinit", OSGetSharedData, 0);
}
}
