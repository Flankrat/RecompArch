// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The PlayStation 2's row in the hub (runtime/install/library_consoles.h): its family is the library recomparch_ps2 (ps2_family.cpp).
#include "install/folder_files.h"
#include "install/library_consoles.h"
#include "install/rom_disc.h"

#include <cctype>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

// A PlayStation 2 program file: an ELF of 32 bits, little-endian, that can be run (type 2), for MIPS. The PSP's are the same but for the
// kind of processor in e_flags: the PlayStation 2's names its own (0x00920000, the R5900), the PSP's its own (0x00A20000).
inline bool Ps2Start(const uint8_t* first, size_t size)
{
    const auto word = [&](size_t at) { return first[at] | first[at + 1] << 8 | first[at + 2] << 16 | (uint32_t)first[at + 3] << 24; };
    return size >= 52 && std::memcmp(first, "\x7F" "ELF\1\1", 6) == 0 && word(16) == (2u | 8u << 16) && (word(36) & 0x00FF0000) == 0x00920000;
}
inline bool IsPs2(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear(); // (a program file doesn't name itself)
    return Ps2Start(rom, size);
}

// ---- Discs: a text file, SYSTEM.CNF, names the program in a line "BOOT2 = cdrom0:\SLUS_203.12;1". (A PlayStation 1 disc's says BOOT; the
// same facts as in ps2_elf.h, ReadSystemCnf, which the player's side uses.) The name between the colon and the semicolon, or "".
inline std::string Ps2BootFile(const std::vector<uint8_t>& cnf)
{
    const std::string text(cnf.begin(), cnf.end());
    for (size_t at = 0; at < text.size();)
    {
        const size_t end = std::min(text.find_first_of("\r\n", at), text.size());
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        const size_t equals = line.find('='), first = line.find_first_not_of(" \t");
        if (equals == std::string::npos) continue;
        std::string key = line.substr(first, equals - first);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        for (char& c : key)
            if (c >= 'a' && c <= 'z') c = char(c - 32);
        if (key != "BOOT2") continue;
        const size_t colon = line.find(':', equals), from = line.find_first_not_of(" \t\\/", colon == std::string::npos ? equals + 1 : colon + 1);
        return from == std::string::npos ? "" : line.substr(from, line.find_first_of("; \t", from) - from);
    }
    return {};
}
inline bool Ps2Disc(DiscSource& disc, RomDisc& out)
{
    DiscFile file;
    std::vector<uint8_t> text;
    if (disc.medium() == DiscMedium::GdRom || !DiscFiles_Find(disc, "SYSTEM.CNF", file) || !DiscFiles_Read(disc, file, text, 4096)) return false;
    const std::string program = Ps2BootFile(text);
    if (program.empty()) return false;
    // (a disc doesn't name itself: the file system's name is mostly a number or a leftover)
    if (!DiscFiles_Find(disc, program, file) || !DiscFiles_Read(disc, file, out.program, 32u << 20))
        out.refuse = "this PlayStation 2 disc's program (" + program + ") can't be read: its image is damaged or cut off";
    else if (!Ps2Start(out.program.data(), out.program.size()))
        out.refuse = "this PlayStation 2 disc's program (" + program + ") is not in a form that can be played: it is encrypted or damaged";
    return true;
}

// ---- Programs with their data beside them, which the family reads from the folder the program lies in (ps2_family.cpp)
struct Ps2Beside
{
    bool own = false;       // the folder is this program's alone, with something in it besides
    std::string other;      // what in the folder speaks against it
    std::string needs;      // a file or folder beside the program whose name stands in the program
};
// Any name will do for a PlayStation 2 program and its folder, so the folder is the program's only if something says so: a SYSTEM.CNF there
// names the program, the folder is called like it, or the program holds the name of something beside it. And nothing in it may
// be a game of its own, or more than a disc holds.
inline Ps2Beside Ps2Folder_Look(const std::filesystem::path& file)
{
    namespace fs = std::filesystem;
    using namespace folder_files;
    Ps2Beside out;
    std::error_code ec, no;
    uint8_t head[52] = {};
    std::ifstream in(file, std::ios::binary);
    if (!in.read((char*)head, sizeof(head)) || !Ps2Start(head, sizeof(head))) return out;
    const fs::path main = fs::absolute(file, ec).lexically_normal(), root = main.parent_path();
    if (IsShared(root)) return out;
    constexpr size_t kMost = 4096, kMostNames = 200;
    std::vector<fs::path> beside;
    std::string named;      // the program in SYSTEM.CNF, small letters
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        if (beside.size() >= kMost) return out.other = "more than 4096 files", out;
        if (it->path().filename() != main.filename() && !IsSystems(it->path())) beside.push_back(it->path());
        if (LowerName(it->path()) != "system.cnf" || !it->is_regular_file(no)) continue;
        std::ifstream cnf(it->path(), std::ios::binary);
        std::vector<uint8_t> text(4096);
        cnf.read((char*)text.data(), (std::streamsize)text.size());
        text.resize((size_t)cnf.gcount());
        named = Lower(Ps2BootFile(text));
    }
    if (ec || beside.empty()) return out;
    if (!named.empty() && named != LowerName(main)) return out;      // (another program's folder: the one it names)
    std::sort(beside.begin(), beside.end());
    const std::string folder = LowerName(root), stem = Lower(Text(main.stem()));
    const bool alike = stem.size() >= 3 && folder.starts_with(stem) && (folder.size() == stem.size() || !std::isalnum((unsigned char)folder[stem.size()]));
    const uint64_t size = fs::file_size(main, ec);
    if (ec || size > 64u << 20) return out;                           // (as the family: no program is larger)
    in.seekg(0);
    std::string program((size_t)size, '\0');
    in.read(program.data(), (std::streamsize)program.size());
    program = Lower(std::move(program));
    for (size_t i = 0; i < beside.size() && i < kMostNames && out.needs.empty(); i++)
    {
        const std::string name = LowerName(beside[i]);
        const bool is = fs::is_directory(beside[i], no) ? program.find(name + "/") != std::string::npos || program.find(name + "\\") != std::string::npos
                                                       : name.size() >= 5 && program.find(name) != std::string::npos;
        if (is) out.needs = Text(beside[i].filename());
    }
    if (named.empty() && !alike && out.needs.empty()) return out;
    size_t seen = 0;
    uint64_t bytes = 0;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        const fs::path& p = it->path();
        if (++seen > kMost) return out.other = "more than 4096 files", out;
        if (it->is_directory(no) || p == main) continue;
        bytes += it->file_size(no);
        if (IsImage(p) || IsCartridge(p) || (named.empty() && Lower(Text(p.extension())) == ".elf")) return out.other = Text(p.filename()), out;
    }
    if (bytes > 9ull << 30) return out.other = "more than a disc holds", out;
    out.own = !ec;
    return out;
}
inline int Ps2Folder(const std::filesystem::path& file) { return Ps2Folder_Look(file).own ? 1 : 0; }
// Said once it is installed: the program came without files that it names
inline std::string Ps2Folder_Note(const std::filesystem::path& file)
{
    const Ps2Beside is = Ps2Folder_Look(file);
    if (is.own || is.needs.empty() || is.other.empty()) return {};
    return "Only the program was installed, without the files beside it, because its folder holds something that doesn't look like a part of this game (" + is.other +
           "). The program may need them (" + is.needs + "). If it doesn't start or something is missing in it, put it and its files into a folder with nothing else "
           "in it, and install it again from there. Its saves stay.";
}

inline const LibraryConsole kLibraryConsole_ps2 = {
    .rom = { .console = "ps2", .name = "PlayStation 2", .core = "core_ps2", .family = "ps2", .idPrefix = "PS2", .extensions = ".elf",
             .pads = 2, .color = { 0.20f, 0.30f, 0.80f }, .recognise = IsPs2, .unfinished = false, .starts = Ps2Start,
             .library = "recomparch_ps2",
             // (ps2_family.cpp)
             .buttons = "the D-pad and both sticks are the console's own. A is Cross, B is Circle, X is Square and Y is Triangle. "
                        "The shoulder buttons are L1 and R1, the triggers L2 and R2, the pressed sticks L3 and R3, Start is Start, "
                        "and Back is Select.",
             .disc = Ps2Disc, .folder = Ps2Folder, .note = Ps2Folder_Note, .folderKeepsId = true },
    .files = "ISO, CUE, CHD, BIN, ELF (with the files beside it)",
    .noSystemFiles = "None needed: RecompArch has its own stand-in for the console's system software.",
};
