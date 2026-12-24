// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Files of consoles that RecompArch can't play yet, so that the list of found games can name the console (rom_games.cpp
// Rom_Unsupported). Once a console's games can be played, take its line out of kUnsupportedConsoles: nothing else knows of it.
// Told by the format's own marks, never by a guess: what fits no line is no such file.
#include "game_file.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

struct UnsupportedConsole
{
    const char* name;      // as the console's row in the hub will have it
    const char* endings;   // its files' endings, each between spaces; discs (.iso .bin .cue) are told by their contents
};
inline constexpr UnsupportedConsole kUnsupportedConsoles[] = {
    { "Wii U", " .wud .wux .wua " },
    { "Nintendo 3DS", " .3ds .cci .cxi .cia .3dsx " },
    { "PlayStation", " " },   // (discs only: its homebrew programs can be played)
    { "PlayStation 2", " " },
    { "PlayStation 3", " " },
    { "PSP", " .pbp " },
    { "PSP or PlayStation 2", " .cso " },   // (both consoles' discs are packed this way, and the packing hides which)
    { "PlayStation Vita", " .vpk " },
    { "Dreamcast", " .gdi .cdi " },
    { "Sega Saturn", " " },
    { "WonderSwan", " .ws .wsc " },
    { "TurboGrafx-16", " .pce " },
};

namespace unsupported_consoles
{
namespace fs = std::filesystem;

// Whether these bytes are at this place of the file
inline bool Has(const fs::path& file, uint64_t at, std::string_view mark)
{
    char have[32];
    return mark.size() <= sizeof(have) && GameFile_Read(file, at, have, mark.size()) == mark.size() && !std::memcmp(have, mark.data(), mark.size());
}

// Whether a file with one of the endings above is what the ending says. Other programs use some of them too: .3ds is also a
// 3D model, .vpk a package of PC games, .cso a compiled shader
inline bool EndingFits(const std::string& ending, const fs::path& file)
{
    using namespace std::string_view_literals;
    const uint64_t size = GameFile_Size(file);
    if (ending == ".3ds" || ending == ".cci") return Has(file, 0x100, "NCSD");
    if (ending == ".cxi") return Has(file, 0x100, "NCCH");
    if (ending == ".cia") return Has(file, 0, "\x20\x20\0\0"sv);   // (its header's size)
    if (ending == ".3dsx") return Has(file, 0, "3DSX");
    if (ending == ".pbp") return Has(file, 0, "\0PBP"sv);
    if (ending == ".cso") return Has(file, 0, "CISO");
    if (ending == ".vpk") return Has(file, 0, "PK\3\4");
    if (ending == ".cdi")   // (its last 8 bytes: the version, 2 to 3.5, and where its table is)
        return size > 8 && (Has(file, size - 8, "\4\0\0\x80"sv) || Has(file, size - 8, "\5\0\0\x80"sv) || Has(file, size - 8, "\6\0\0\x80"sv));
    if (ending == ".gdi")   // (a text that begins with the number of tracks)
    {
        char c = 0;
        return GameFile_Read(file, 0, &c, 1) == 1 && c >= '1' && c <= '9';
    }
    if (ending == ".ws" || ending == ".wsc")   // (its last 16 bytes begin with the jump that starts the game)
        return size >= 0x10000 && size % 0x10000 == 0 && Has(file, size - 16, "\xEA");
    if (ending == ".pce") return size >= 0x2000 && (size % 0x2000 == 0 || size % 0x2000 == 0x200);   // (no mark; some have 512 bytes in front)
    return size > 0;   // .wud .wux .wua: nothing else is called that
}

// The console of a disc's image, from the few sectors that say it; "": none of these
inline std::string DiscConsole(const fs::path& file)
{
    if (Has(file, 0, "WUP-")) return "Wii U";
    // sectors of 2048 bytes, or whole ones of 2352 with their data at 16 (mode 1) or 24 (mode 2)
    struct Layout { uint32_t sector, data; };
    for (const Layout l : { Layout{ 2048, 0 }, Layout{ 2352, 16 }, Layout{ 2352, 24 } })
    {
        const auto at = [&](uint64_t sector) { return sector * l.sector + l.data; };
        if (Has(file, at(0), "SEGA SEGASATURN ")) return "Sega Saturn";
        if (Has(file, at(0), "SEGA SEGAKATANA ")) return "Dreamcast";
        if (Has(file, at(1), "PlayStation3")) return "PlayStation 3";
        if (Has(file, at(1) + 0x20, "PC Engine CD-ROM SYSTEM")) return "TurboGrafx-16";
        // the volume descriptor (ISO 9660): the system's name at 8, the main folder's sector at 158
        uint8_t volume[190];
        if (GameFile_Read(file, at(16), volume, sizeof(volume)) != sizeof(volume) || std::memcmp(volume, "\1CD001\1", 7)) continue;
        if (!std::memcmp(volume + 8, "PSP GAME ", 9)) return "PSP";
        if (std::memcmp(volume + 8, "PLAYSTATION ", 12)) return {};
        // PlayStation and PlayStation 2 discs have the same name there. SYSTEM.CNF in the main folder tells them apart: it
        // names the program to start behind BOOT or BOOT2
        const auto le32 = [](const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; };
        for (uint64_t s = 0; s < 4; s++)   // (a folder's start is enough)
        {
            uint8_t folder[2048];
            const size_t have = GameFile_Read(file, at(le32(volume + 158) + s), folder, sizeof(folder));
            for (size_t e = 0; e + 34 <= have && folder[e] >= 34 && e + folder[e] <= have; e += folder[e])
            {
                const std::string_view name((const char*)folder + e + 33, std::min<size_t>(folder[e + 32], folder[e] - 33));
                if (name != "SYSTEM.CNF;1") continue;
                char text[512];
                const std::string_view cnf(text, GameFile_Read(file, at(le32(folder + e + 2)), text, std::min<size_t>(sizeof(text), le32(folder + e + 10))));
                return cnf.find("BOOT2") != cnf.npos ? "PlayStation 2" : cnf.find("BOOT") != cnf.npos ? "PlayStation" : "";
            }
        }
        return {};
    }
    return {};
}

// The line of a file with this ending (small letters); disc: the image to look into, for a .cue the one it names. Null: none
inline const UnsupportedConsole* Find(const fs::path& file, const std::string& ending, const fs::path& disc)
{
    const std::string name = ending == ".iso" || ending == ".bin" || ending == ".cue" ? DiscConsole(disc) : "";
    for (const UnsupportedConsole& c : kUnsupportedConsoles)
        if (name.empty() ? !ending.empty() && std::strstr(c.endings, (" " + ending + " ").c_str()) && EndingFits(ending, file) : name == c.name) return &c;
    return nullptr;
}
}   // namespace unsupported_consoles
