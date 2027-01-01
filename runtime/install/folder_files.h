// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The files of a game that comes as a folder, for every console that copies such a folder whole (rom_sets.cpp, xbox_disc.cpp): which
// files they are, and whether the folder is the game's own at all. Everything in it is copied, so a folder that holds other things
// too (the player's downloads, all of his games) is refused, and nothing outside it is ever taken. Header only: the consoles' own rows
// use it too, and the tests compile those without the installer.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <functional>
#include <initializer_list>
#include <string>
#include <system_error>
#include <vector>

namespace folder_files
{
namespace fs = std::filesystem;

constexpr size_t kMostFiles = 100000;   // more is somebody's whole drive

inline std::string Text(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
inline std::string Lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}
inline std::string LowerName(const fs::path& p) { return Lower(Text(p.filename())); }

// A whole game in one file, by its ending: a disc's image or a package
inline bool IsImage(const fs::path& file)
{
    const std::string ending = Lower(Text(file.extension()));
    for (const char* e : { ".iso", ".xiso", ".gcm", ".rvz", ".wia", ".wbfs", ".ciso", ".gcz", ".cue", ".gdi", ".cdi", ".chd", ".cso", ".zso", ".wud", ".wux", ".vpk", ".cia" })
        if (ending == e) return true;
    return false;
}
// A cartridge's game
inline bool IsCartridge(const fs::path& file)
{
    const std::string ending = Lower(Text(file.extension()));
    for (const char* e : { ".gb", ".gbc", ".gba", ".nes", ".sfc", ".smc", ".md", ".gen", ".sms", ".gg", ".sg", ".vb", ".ws", ".wsc", ".pce", ".nds", ".3ds", ".cci", ".cxi", ".3dsx", ".z64", ".v64", ".n64" })
        if (ending == e) return true;
    return false;
}

// What the system itself leaves in folders: no part of a game, and it comes and goes
inline bool IsSystems(const fs::path& file)
{
    const std::string name = LowerName(file);
    return name == "thumbs.db" || name == "desktop.ini" || name == ".ds_store";
}

// A folder where a player has all kinds of things: a drive's top, his own folder, Downloads, Desktop, Documents
inline bool IsShared(const fs::path& root)
{
    const std::string name = LowerName(root);
    if (!root.has_relative_path() || name == "downloads" || name == "desktop" || name == "documents") return true;
    std::error_code ec;
    for (const char* v : { "USERPROFILE", "HOME" })
        if (const char* home = std::getenv(v); home && *home && fs::equivalent(root, fs::path(home), ec)) return true;
    return false;
}

// Another game in the folder `root` of the game with this main file, as in a folder with all of a player's games into which one was unpacked:
// its name, or "". Only what lies right in `root` and in the folders there is looked at, and the game's own folders aren't: games do hold
// second copies of themselves and films called .iso deeper down
inline std::string OtherGame(const fs::path& root, const fs::path& main)
{
    std::error_code ec, no;
    const fs::path inside = main.lexically_relative(root), first = inside.empty() ? inside : *inside.begin();
    const bool right = first == main.filename();                                        // (the main file lies right in `root`: its other folders can have any name ...)
    const bool xbox = LowerName(main) == "default.xbe" || LowerName(main) == "default.xex";   // (... and a disc with demos has a program in each)
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        const fs::path& p = it->path();
        if (it->symlink_status(no).type() != fs::file_type::directory)
        {
            if (p != main && IsImage(p)) return Text(p.filename());
            continue;
        }
        const std::string name = LowerName(p);
        if (p.filename() == first || (!right && (name == "content" || name == "meta"))) continue;
        const auto has = [&](const char* what) { return fs::exists(p / what, no); };
        if (has("PS3_GAME") || has("USRDIR/EBOOT.BIN") || has("sys/main.dol") || (has("code") && has("content")) || has("EBOOT.PBP") || (!xbox && (has("default.xbe") || has("default.xex"))))
            return Text(p.filename());
        if (right) continue;
        std::error_code deeper;
        for (fs::directory_iterator in(p, deeper), last; !deeper && in != last; in.increment(deeper))
            if (IsImage(in->path())) return Text(in->path().filename());
    }
    return {};
}

struct File
{
    fs::path from;
    std::string to;      // its place in the folder, with "/", UTF-8
    uint64_t size = 0;
};
struct List
{
    std::vector<File> files;             // by name, so in an order that doesn't depend on the drive
    std::vector<std::string> folders;    // empty ones too
    uint64_t bytes = 0;
};

// Lists the game's folder `root`; main: the game's main file in it. leaveOut: says of a file (and its size) that it isn't part of the game.
// known: the console has made sure itself that the folder is this game's alone. false: error, for the player, without its full stop
inline bool Read(const fs::path& root, const fs::path& main, List& out, std::string& error, const std::function<bool(const fs::path&, uint64_t)>& leaveOut = {}, bool known = false)
{
    out = {};
    if (IsShared(root)) return error = "this game's files lie among others: put them into a folder of their own first", false;
    if (const std::string other = known ? std::string() : OtherGame(root, main); !other.empty())
        return error = "this game's files lie among others (" + other + "): put them into a folder of their own first", false;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        // (as it is itself, not where a link leads. A link's file would be missing in the install, or come from anywhere)
        const fs::file_type kind = it->symlink_status(ec).type();
        if (ec) break;
        const auto place = [&] { return Text(it->path().lexically_relative(root).generic_u8string()); };
        if (kind == fs::file_type::directory)
        {
            out.folders.push_back(place());
            continue;
        }
        if (kind != fs::file_type::regular)
            return error = "this game's folder holds a link to another place (" + Text(it->path().filename()) + "): copy the files themselves into it", false;
        if (IsSystems(it->path())) continue;
        const uint64_t size = it->file_size(ec);
        if (leaveOut && !ec && leaveOut(it->path(), size)) continue;
        out.files.push_back({ it->path(), place(), size });
        out.bytes += size;
        if (out.files.size() > kMostFiles) return error = std::format("the folder {} has more files than any game", Text(root.filename())), false;
    }
    if (ec) return error = "the game's folder can't be read", false;
    std::sort(out.files.begin(), out.files.end(), [](const File& a, const File& b) { return a.to < b.to; });
    return true;
}
}   // namespace folder_files
