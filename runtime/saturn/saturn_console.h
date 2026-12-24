// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Saturn's row in the hub (runtime/install/library_consoles.h).
#include "install/library_consoles.h"
#include "install/rom_disc.h"
#include "saturn/saturn_settings.h"

#include <cstring>

// ---- Saturn programs by themselves (homebrew as an ELF file): for a SuperH processor, higher byte first (the
// Dreamcast's have the lower one first), a finished program. It holds no title. Plain code (.bin) has nothing to know it by.
inline bool SaturnStart(const uint8_t* first, size_t size)
{
    return size >= 52 && std::memcmp(first, "\x7F" "ELF\x01\x02", 6) == 0 && first[16] == 0 && first[17] == 2 && first[18] == 0 && first[19] == 42;
}
inline bool IsSaturn(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    return SaturnStart(rom, size);
}

// ---- Saturn discs: a header in the first sector, and the first file of the root directory is the first program (the same facts as in
// saturn/disc_start.cpp, which starts it). The build step gets that program as an ELF file with the address from the header.
inline bool SaturnDisc(DiscSource& disc, RomDisc& out)
{
    uint8_t header[2048];
    if (disc.medium() == DiscMedium::GdRom || disc.medium() == DiscMedium::Dvd || !disc.read_data(0, 1, header) ||
        std::memcmp(header, "SEGA SEGASATURN", 15) != 0) return false;
    out.title = DiscFiles_Text(header + 0x60, 0x70);
    // "CD-1/2": disc 1 of 2. Some discs write other things here; then it is the only disc
    const std::string numbers = DiscFiles_Text(header + 0x38, 8);
    if (numbers.size() == 6 && numbers.compare(0, 3, "CD-") == 0 && numbers[4] == '/' && numbers[3] > '0' && numbers[5] <= '9' && numbers[3] <= numbers[5])
    {
        out.number = numbers[3] - '0', out.count = numbers[5] - '0';
        // (the discs of one game have the same title and maker; the product number can differ in its last letters)
        out.set = DiscFiles_Text(header + 0x10, 16) + "/" + out.title;
    }
    DiscVolume volume;
    std::vector<DiscFile> files;
    if (!DiscFiles_Volume(disc, volume) || !DiscFiles_List(disc, volume.root, files))
    {
        out.refuse = "this Saturn disc's list of files can't be read: its image is damaged or cut off";
        return true;
    }
    for (const DiscFile& f : files)
    {
        if (f.folder) continue;
        std::vector<uint8_t> code;
        const uint32_t address = (uint32_t(header[0xF0]) << 24 | header[0xF1] << 16 | header[0xF2] << 8 | header[0xF3]) & 0x1FFFFFFF;
        const bool fits = (address >= 0x06000000 && uint64_t(address) + f.size <= 0x06100000) || (address >= 0x00200000 && uint64_t(address) + f.size <= 0x00300000);
        if (!f.size || !fits || (address & 1)) out.refuse = "this Saturn disc's first program (" + f.name + ") doesn't fit into the console's memory: the disc is damaged or no game";
        else if (!DiscFiles_Read(disc, f, code)) out.refuse = "this Saturn disc's first program (" + f.name + ") can't be read: its image is damaged or cut off";
        else out.program = DiscProgram_Elf(42, true, address, address, code);
        return true;
    }
    out.refuse = "this Saturn disc has no program to start";
    return true;
}

inline const LibraryConsole kLibraryConsole_saturn = {
    // (unfinished: hidden until its own evidence is in, as the others were)
    .rom = { .console = "saturn", .name = "Sega Saturn", .core = "core_saturn", .family = "saturn", .idPrefix = "SAT", .extensions = ".elf",
             .pads = 2, .color = { 0.55f, 0.60f, 0.70f }, .recognise = IsSaturn, .unfinished = true, .starts = SaturnStart,
             .library = "recomparch_saturn",
             // (family.cpp Buttons())
             .buttons = "the D-pad or left stick moves. A and B are A and B, the right shoulder button is C, X and Y are X and Y, "
                        "and the left shoulder button is Z. The triggers are L and R, and Start is Start.",
             .disc = SaturnDisc },
    .files = "CUE, CHD, ISO, BIN, ELF",
    .noSystemFiles = "None needed: RecompArch has its own start-up program.",
    .settings = kRaSaturnSettings,
    .settingCount = RA_SATURN_SETTING_COUNT,
};
