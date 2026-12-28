// SPDX-License-Identifier: GPL-3.0-or-later
// The PSP's games that are more than one file, for its row in the hub (psp_console.h; install/rom_disc.h, rom_games.h): discs (UMD), and
// programs with their data beside them. Only standard headers and the disc reader: the installer uses this without the console.
#pragma once
#include "install/rom_disc.h"
#include "psp/psp_recognise.h"

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

// A PSP's disc: its file system says "PSP GAME". The console starts PSP_GAME/SYSDIR/EBOOT.BIN and nothing else.
inline bool PspDisc(DiscSource& disc, RomDisc& out)
{
    if (disc.medium() == DiscMedium::GdRom) return false;
    DiscVolume volume;
    if (!DiscFiles_Volume(disc, volume)) return false;
    const bool film = volume.system == "UMD VIDEO" || volume.system == "UMD AUDIO";
    if (volume.system != "PSP GAME" && !film) return false;
    if (disc.medium() == DiscMedium::Cd)     // (a .chd made with chdman's "createcd"; the console reads sectors of 2048 bytes)
    {
        out.refuse = "this PSP disc is packed as if it were a CD, which RecompArch's PSP can't read. Take the .iso, or pack it with chdman's createdvd";
        return true;
    }
    DiscFile file;
    std::vector<uint8_t> data;
    // (some film discs have a game on them, too)
    const bool there = DiscFiles_Find(disc, "PSP_GAME/SYSDIR/EBOOT.BIN", file);
    if (film && !there)
    {
        out.refuse = volume.system == "UMD VIDEO" ? "this is a film disc (UMD Video), not a game" : "this is a music disc (UMD Music), not a game";
        return true;
    }
    DiscFile about;
    if (DiscFiles_Find(disc, "PSP_GAME/PARAM.SFO", about) && DiscFiles_Read(disc, about, data, 1u << 20))
    {
        // (one line, without what can't be shown)
        for (const char c : psp_recognise::Title(data.data(), data.size()))
            if ((unsigned char)c >= 0x20) out.title += c;
            else if (!out.title.empty() && out.title.back() != ' ') out.title += ' ';
    }
    for (const std::filesystem::path& image : disc.files())
        if (image.extension() == ".zso" || image.extension() == ".ZSO")
        {
            out.refuse = "this PSP disc is packed as a .zso, which RecompArch's PSP can't read. Turn it into an .iso or .cso first";
            return true;
        }
    if (!there) out.refuse = "this PSP disc has no program to start (PSP_GAME/SYSDIR/EBOOT.BIN), or its image is damaged or cut off";
    else if (!DiscFiles_Read(disc, file, data)) out.refuse = "this PSP disc's program can't be read: its image is damaged or cut off";
    else if (data.size() >= 4 && !std::memcmp(data.data(), "~PSP", 4))
        out.refuse = "this disc's program is encrypted, and RecompArch can only play PSP games whose program isn't";
    else if (!psp_recognise::Program(data.data(), data.size())) out.refuse = "this PSP disc's program (EBOOT.BIN) is no PSP program: the disc is damaged or its files were changed";
    else out.program = std::move(data);
    return true;
}

// A program with its data beside it: a PSP only starts a file called EBOOT.PBP in a folder of the game's own (PSP/GAME/<name>/), so such a
// folder is the game's, unless other games lie in it. (A .zip is no sign of that: many programs keep their data in one.) A program by itself
// is the whole game.
inline int PspFolder(const std::filesystem::path& file)
{
    const auto low = [](const std::filesystem::path& p) {
        std::string s;
        for (const char8_t c : p.u8string()) s += c >= u8'A' && c <= u8'Z' ? char(c + 32) : char(c);
        return s;
    };
    if (low(file.filename()) != "eboot.pbp") return 0;
    std::error_code ec, no;
    bool beside = false;
    int seen = 0;
    for (std::filesystem::directory_iterator it(file.parent_path(), std::filesystem::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        if (++seen > 4096) return 0;
        const std::string name = low(it->path().filename()), ending = low(it->path().extension());
        if (name == "eboot.pbp") continue;
        if (it->is_directory(no))
        {
            if (std::filesystem::exists(it->path() / "EBOOT.PBP", no)) return 0;
        }
        else
            for (const char* other : { ".pbp", ".iso", ".cso", ".zso", ".chd", ".7z", ".rar", ".exe" })
                if (ending == other) return 0;
        beside = true;
    }
    return !ec && beside ? 1 : 0;
}
