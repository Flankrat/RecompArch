// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Nintendo 3DS's row for the hub (install/library_consoles.h): only standard headers and family.h
#include <cstring>
#include <string>

#include "install/library_consoles.h"
#include "n3ds/n3ds_settings.h"

// Homebrew (3DSX), a program (NCCH: .cxi, .app) or a card image (NCSD: .3ds, .cci)
inline bool N3dsStart(const uint8_t* first, size_t size)
{
    if (size >= 0x20 && !std::memcmp(first, "3DSX", 4)) return true;
    return size >= 0x104 && (!std::memcmp(first + 0x100, "NCCH", 4) || !std::memcmp(first + 0x100, "NCSD", 4));
}
inline bool IsN3ds(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    if (!N3dsStart(rom, size)) return false;
    // homebrew says where its icon file is: 16 languages of 0x200 bytes behind 8, each with a short name of 64 letters
    if (std::memcmp(rom, "3DSX", 4) || size < 0x2C || rom[4] < 0x2C) return true;
    const auto u32 = [&](size_t at) { return (uint32_t)rom[at] | (uint32_t)rom[at + 1] << 8 | (uint32_t)rom[at + 2] << 16 | (uint32_t)rom[at + 3] << 24; };
    const uint64_t icon = u32(0x20), english = icon + 8 + 0x200, have = size < kRomWhole ? size : kRomWhole;   // (what is at hand of a large file)
    if (!icon || english + 0x80 > have || std::memcmp(rom + icon, "SMDH", 4)) return true;
    for (int i = 0; i < 64; i++)
    {
        const uint32_t c = (uint32_t)rom[english + 2 * i] | (uint32_t)rom[english + 2 * i + 1] << 8;
        if (!c) break;
        if (c < 0x20 || c > 0x7E) { title.clear(); break; }      // (then the hub names it after its file)
        title += (char)c;
    }
    return true;
}
// The game's header (NCCH) in what is at hand of a file (its first kRomWhole bytes): at the start, or where a card image has its first partition
inline const uint8_t* N3dsProgram(const uint8_t* rom, size_t size)
{
    const uint64_t have = size < kRomWhole ? size : kRomWhole;
    if (have < 0xA00) return nullptr;
    if (!std::memcmp(rom + 0x100, "NCCH", 4)) return rom;
    if (std::memcmp(rom + 0x100, "NCSD", 4) || rom[0x18E] > 8) return nullptr;
    const uint64_t at = (uint64_t)((uint32_t)rom[0x120] | (uint32_t)rom[0x121] << 8 | (uint32_t)rom[0x122] << 16 | (uint32_t)rom[0x123] << 24) * (0x200ull << rom[0x18E]);
    return at + 0xA00 <= have && !std::memcmp(rom + at + 0x100, "NCCH", 4) ? rom + at : nullptr;
}
// Why one of its games can't be played (tools/n3ds/unpack.py says the same when it takes the file apart, and checks more)
inline const char* N3dsRefuse(const uint8_t* rom, size_t size)
{
    if (size >= 4 && !std::memcmp(rom, "3DSX", 4)) return nullptr;
    const uint8_t* program = N3dsProgram(rom, size);
    if (!program) return "This 3DS file has no game in it that can be read.";
    if (!(program[0x18D] & 2)) return "This 3DS file holds no game that can be run, only data (a manual or an add-on).";
    // not marked as readable: it is all the same if the program's number is there a second time, in the part that would be encrypted
    if (!(program[0x18F] & 4) && std::memcmp(program + 0x118, program + 0x200 + 0x200, 8))
        return "This 3DS game file is encrypted, which this version can't read. It takes decrypted files made from games you own.";
    return nullptr;
}
inline const LibraryConsole kLibraryConsole_n3ds = {
    .rom = { .console = "n3ds", .name = "Nintendo 3DS", .core = "core_n3ds", .family = "n3ds", .idPrefix = "N3DS", .extensions = ".3dsx .cxi .3ds .cci",
             .pads = 1, .color = { 0.80f, 0.20f, 0.25f }, .recognise = IsN3ds, .unfinished = false, .starts = N3dsStart, .refuse = N3dsRefuse,
             .largest = 4ull << 30,     // (the largest card)
             .library = "recomparch_n3ds",
             // (n3ds_family.cpp Held())
             .buttons = "the D-pad is the D-pad, the left stick the Circle Pad, and the right stick the C-Stick. The four buttons "
                        "count by where they lie, as on the 3DS: A is B, B is A, X is Y and Y is X. The shoulder buttons are L and "
                        "R, the triggers ZL and ZR, Start is Start, and Back is Select. The mouse is the finger on the lower "
                        "screen: hold its left button down there to touch." },
    .files = "3DSX, CXI, 3DS, CCI or CIA",
    .noSystemFiles = "None needed: RecompArch has its own replacements for the console's system and font.",
    .settings = kRaN3dsSettings, .settingCount = RA_N3DS_SETTING_COUNT,
    .needsKey = true, .key = PlayerKey::N3ds,
    .otherFiles = ".cia",
    .otherFilesSay = "this is a package for installing on a Nintendo 3DS (CIA), which can't be opened here: take the game as a decrypted .3ds, .cci or .cxi file",
};
