// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A GameCube or Wii game as a folder of files instead of a disc image, as Dolphin's "Extract Entire Disc" writes it (the layout is
// the one an install has too, install.h): sys/ with boot.bin, bi2.bin, apploader.img, main.dol and fst.bin, files/ with the disc's
// files, and for a Wii disc disc/header.bin, disc/region.bin, ticket.bin, tmd.bin and cert.bin beside them. A whole Wii disc has
// that in its DATA folder; beside it lie UPDATE and CHANNEL with the console's own software, and for some games partitions named by four
// letters ("P-HA8E": the demos on Super Smash Bros. Brawl's disc). The game's main file is sys/main.dol.
// The folder comes from anywhere, so nothing in it is believed: names, sizes and numbers are checked.
#include "file_names.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace disc_folder
{
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

inline std::string Text(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
inline std::string LowerName(const fs::path& p)
{
    std::string s = Text(p.filename());
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}
inline uint32_t Word(const Bytes& b, size_t at) { return (uint32_t)b[at] << 24 | (uint32_t)b[at + 1] << 16 | (uint32_t)b[at + 2] << 8 | b[at + 3]; }
inline void PutWord(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(v >> (24 - 8 * i)); }

// The whole file, if it has no more than `most` bytes
inline bool Read(const fs::path& file, size_t most, Bytes& out)
{
    out.clear();
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return false;
    const uint64_t size = fs::file_size(file, ec);
    std::ifstream f(file, std::ios::binary);
    if (ec || !f || size > most) return false;
    out.resize((size_t)size);
    return !size || (bool)f.read((char*)out.data(), (std::streamsize)size);
}

// Whether a folder is a partition of a Wii disc other than the game's, by the name that Dolphin gives it (its NameForPartitionType: letters,
// or a number). A player may call a game's own folder "P3", so such a name only counts beside the disc's DATA
inline bool IsOtherPartition(const fs::path& folder)
{
    const std::string name = LowerName(folder);
    if (name == "update" || name == "channel") return true;
    std::error_code ec;
    if (!fs::is_regular_file(folder.parent_path() / "DATA" / "sys" / "boot.bin", ec)) return false;
    if (name == "install") return true;
    const auto all = [&](size_t from, bool letters) {
        return std::all_of(name.begin() + (ptrdiff_t)from, name.end(), [&](char c) { return (c >= '0' && c <= '9') || (letters && c >= 'a' && c <= 'z'); });
    };
    return (name.size() == 6 && name.starts_with("p-") && all(2, true)) || (name.size() > 1 && name[0] == 'p' && all(1, false));
}

constexpr size_t kBootBytes = 0x440;
// The disc's header (sys/boot.bin): the game's ID at 0, the disc's number and revision at 6 and 7, the name at 0x20. Empty: `file` isn't
// the main file of such a folder
inline Bytes Header(const fs::path& file)
{
    if (LowerName(file) != "main.dol") return {};
    std::error_code ec;
    const fs::path sys = fs::absolute(file, ec).lexically_normal().parent_path(), root = sys.parent_path();
    if (ec || LowerName(sys) != "sys" || IsOtherPartition(root) || !fs::is_directory(root / "files", ec)) return {};
    Bytes boot;
    if (!Read(sys / "boot.bin", 1u << 16, boot) || boot.size() < kBootBytes) return {};
    // (the marks of a Wii and a GameCube disc)
    return Word(boot, 0x18) == 0x5D1C9EA3 || Word(boot, 0x1C) == 0xC2339F3D ? boot : Bytes();
}
inline bool Is(const fs::path& file) { return !Header(file).empty(); }
inline bool IsWii(const Bytes& boot) { return Word(boot, 0x18) == 0x5D1C9EA3; }

struct Folder
{
    fs::path root;                                   // with sys/ and files/ in it
    Bytes boot, bi2, apploader, dol, fst;
    struct File { fs::path from; std::string to; uint64_t size; };
    std::vector<File> files;                         // `to`: its place below files/, with "/", UTF-8
    std::vector<std::string> folders;                // empty ones too
};

// The disc's list of files (sys/fst.bin: 12 bytes an entry, the first one's last word is their number; then the names) against the files that
// are there. A game finds its files by that list, so one that is missing or has another size would only fail while it is played. false: error.
// Names with other than plain characters are left out: how they are written here depends on the program that made the folder
inline bool Matches(const Folder& d, std::string& error)
{
    const char* const damaged = "Damaged or incomplete: the game's list of files (sys/fst.bin).";
    const Bytes& fst = d.fst;
    if (fst.size() < 12) return error = damaged, false;
    const uint64_t count = Word(fst, 8);
    if (!count || count * 12 > fst.size()) return error = damaged, false;
    const size_t names = (size_t)count * 12;
    std::vector<std::pair<uint32_t, std::string>> in = { { (uint32_t)count, "" } };   // the folders around an entry, each with its end
    std::vector<std::pair<std::string, uint64_t>> have;
    for (const Folder::File& f : d.files) have.emplace_back(f.to, f.size);
    std::sort(have.begin(), have.end());
    for (uint32_t i = 1; i < count; i++)
    {
        const size_t at = (size_t)i * 12;
        while (in.size() > 1 && i >= in.back().first) in.pop_back();
        const size_t name = names + (Word(fst, at) & 0xFFFFFF);
        const void* end = name < fst.size() ? std::memchr(&fst[name], 0, fst.size() - name) : nullptr;
        if (!end) return error = damaged, false;
        const std::string path = in.back().second + (const char*)&fst[name];
        const uint32_t last = Word(fst, at + 8);
        if (fst[at])
        {
            if (last <= i || last > in.back().first || in.size() > 128) return error = damaged, false;
            in.emplace_back(last, path + "/");
            continue;
        }
        if (!std::all_of(path.begin(), path.end(), [](char c) { return c >= 0x20 && c < 0x7F; })) continue;
        const auto found = std::lower_bound(have.begin(), have.end(), std::pair<std::string, uint64_t>(path, 0));
        if (found == have.end() || found->first != path) return error = "Damaged or incomplete: the game's folder has no files/" + path + ".", false;
        if (found->second != last)
            return error = "files/" + path + " doesn't have the size that the game's own list of files says. If the folder was changed by hand, install the "
                           "unchanged game and add the changes as a mod.", false;
    }
    return true;
}

// Everything but the contents of files/. false: error, for the player
inline bool Open(const fs::path& file, Folder& out, std::string& error)
{
    out = {};
    std::error_code ec;
    out.boot = Header(file);
    if (out.boot.empty()) return error = "this isn't the main.dol of an unpacked GameCube or Wii disc", false;
    const fs::path sys = fs::absolute(file, ec).lexically_normal().parent_path();
    out.root = sys.parent_path();
    const struct { const char* name; Bytes& to; size_t most; } parts[] = {
        { "bi2.bin", out.bi2, 1u << 20 }, { "apploader.img", out.apploader, 16u << 20 }, { "main.dol", out.dol, 64u << 20 }, { "fst.bin", out.fst, 64u << 20 } };
    for (const auto& p : parts)
        if (!Read(sys / p.name, p.most, p.to) || p.to.empty()) return error = std::string("Damaged or incomplete: the game's folder has no usable sys/") + p.name + ".", false;
    const fs::path files = out.root / "files";
    for (fs::recursive_directory_iterator it(files, ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string to = Text(it->path().lexically_relative(files).generic_u8string());
        const fs::file_type kind = it->symlink_status(ec).type();
        if (kind == fs::file_type::directory) { out.folders.push_back(to); continue; }
        if (kind != fs::file_type::regular) return error = "this game's folder holds a link to another place (" + to + "): copy the files themselves into it", false;
        if (!FileName_IsPlain(Text(it->path().filename()))) return error = "a file of this game has a name that can't be used here: " + to, false;
        out.files.push_back({ it->path(), to, it->file_size(ec) });
        if (out.files.size() + out.folders.size() > 200000) return error = "the game's folder has more files than any disc", false;
    }
    if (ec) return error = "the game's folder can't be read", false;
    return Matches(out, error);
}

// The start of the disc that isn't encrypted (`size` bytes), as an install keeps it: a GameCube disc's from its parts, a Wii disc's header,
// region and a list with the one partition that is here, where the discs have it
inline Bytes Start(const Folder& d, size_t size)
{
    Bytes raw(size);
    const auto put = [&](uint64_t at, const Bytes& b, size_t most) {
        if (at < raw.size()) std::copy_n(b.begin(), std::min({ b.size(), most, raw.size() - (size_t)at }), raw.begin() + (ptrdiff_t)at);
    };
    if (!IsWii(d.boot))
    {
        put(0, d.boot, kBootBytes), put(0x440, d.bi2, 0x2000), put(0x2440, d.apploader, d.apploader.size());
        put(Word(d.boot, 0x420), d.dol, d.dol.size()), put(Word(d.boot, 0x424), d.fst, d.fst.size());
        return raw;
    }
    Bytes header, region;
    put(0, Read(d.root / "disc" / "header.bin", 1u << 16, header) && header.size() >= 0x100 ? header : d.boot, 0x100);
    PutWord(raw, 0x40000, 1), PutWord(raw, 0x40004, 0x40020 >> 2), PutWord(raw, 0x40020, 0x0F800000 >> 2);
    if (Read(d.root / "disc" / "region.bin", 1u << 16, region)) put(0x4E000, region, 0x20);
    return raw;
}
}   // namespace disc_folder
