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

// A file's name or ending in small letters
inline std::string PspDisc_Small(const std::filesystem::path& p)
{
    std::string s;
    for (const char8_t c : p.u8string()) s += c >= u8'A' && c <= u8'Z' ? char(c + 32) : char(c);
    return s;
}

// A PSP's disc: its file system says "PSP GAME". The console starts PSP_GAME/SYSDIR/EBOOT.BIN and nothing else.
inline bool PspDisc(DiscSource& disc, RomDisc& out)
{
    if (disc.medium() == DiscMedium::GdRom) return false;
    DiscVolume volume;
    if (!DiscFiles_Volume(disc, volume)) return false;
    const bool film = volume.system == "UMD VIDEO" || volume.system == "UMD AUDIO";
    if (volume.system != "PSP GAME" && !film) return false;
    // The console reads the 2048 bytes at the start of each sector. A .chd that chdman's "createcd" made of an .iso has them there, too; one
    // with whole CD sectors has other things first, and a list of tracks (.cue) isn't read at all
    const std::vector<std::filesystem::path> files = disc.files();
    const DiscTrack& track = disc.tracks().front();
    const bool chd = !files.empty() && PspDisc_Small(files.front().extension()) == ".chd";
    if (disc.medium() == DiscMedium::Cd && !(chd && track.kind == DiscTrackKind::Mode1 && !track.whole && track.start == 0))
    {
        out.refuse = "this PSP disc's image is in the form of a CD, which RecompArch's PSP can't read. Take an .iso of it, or a .chd made from the .iso";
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
    for (const std::filesystem::path& image : files)
        if (PspDisc_Small(image.extension()) == ".zso")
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
// is the whole game. other: what in the folder speaks against it, if that is why the answer is no
inline bool PspFolder_Is(const std::filesystem::path& file, std::filesystem::path& other)
{
    if (PspDisc_Small(file.filename()) != "eboot.pbp") return false;
    std::error_code ec, no;
    bool beside = false;
    int seen = 0;
    for (std::filesystem::directory_iterator it(file.parent_path(), std::filesystem::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        if (++seen > 4096) return other = "more than 4096 files", false;
        const std::string name = PspDisc_Small(it->path().filename()), ending = PspDisc_Small(it->path().extension());
        if (name == "eboot.pbp") continue;
        if (it->is_directory(no))
        {
            if (std::filesystem::exists(it->path() / "EBOOT.PBP", no)) return other = it->path().filename(), false;
        }
        else
            for (const char* foreign : { ".pbp", ".iso", ".cso", ".zso", ".chd", ".7z", ".rar", ".exe" })
                if (ending == foreign) return other = it->path().filename(), false;
        beside = true;
    }
    return !ec && beside;
}
inline int PspFolder(const std::filesystem::path& file)
{
    std::filesystem::path other;
    return PspFolder_Is(file, other) ? 1 : 0;
}
// Said once it is installed: the program came without what lies beside it
inline std::string PspFolder_Note(const std::filesystem::path& file)
{
    std::filesystem::path other;
    if (PspFolder_Is(file, other) || other.empty()) return {};
    const std::u8string name = other.u8string();
    return "Only the EBOOT.PBP was installed, because its folder holds something that doesn't look like a part of this game (" +
           std::string(name.begin(), name.end()) + "). The game's own data may be missing. If it doesn't start or lacks pictures or sound, "
           "put the EBOOT.PBP and its files into a folder with nothing else in it, and install it from there.";
}
