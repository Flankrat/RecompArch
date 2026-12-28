// SPDX-License-Identifier: GPL-3.0-or-later
// Games that come as a folder of files (folder_games.h).
#include "folder_games.h"
#include "disc_folder.h"
#include "install.h"
#include "locked_games.h"
#include "rom_games.h"
#include "rom_sets.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
std::string Lower(std::string s)
{
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
std::string NameOf(const fs::path& p) { return Lower(Utf8(p.filename())); }
std::string EndingOf(const fs::path& p) { return Lower(Utf8(p.extension())); }
// One spelling for each file, so that paths can be compared
fs::path Plain(const fs::path& p)
{
    std::error_code ec;
    fs::path full = fs::absolute(p, ec).lexically_normal();
    if (!full.has_filename()) full = full.parent_path();   // ("games/")
    return ec ? p : full.make_preferred();
}
bool HasEnding(const RomConsole& c, const std::string& ending)
{
    std::istringstream list(c.extensions);
    for (std::string e; list >> e;)
        if (e == ending) return true;
    return false;
}
bool IsXboxProgram(const fs::path& p) { const std::string name = NameOf(p); return name == "default.xex" || name == "default.xbe"; }

constexpr int kDeepest = 4;              // folders below the one that was picked: a PS3 disc's program is two down, and it may be packed in one or two more
constexpr size_t kMostLooked = 20000;    // files and folders
constexpr size_t kMostCompared = 12;     // games of which it is asked whether they are the same one

// The names of the tracks that the lists (.cue, .gdi) among these files hold, small letters: those files are no games of their own
std::set<fs::path> TracksOf(const std::vector<fs::path>& files)
{
    std::set<fs::path> tracks;
    for (const fs::path& list : files)
    {
        const std::string ending = EndingOf(list);
        if (ending != ".cue" && ending != ".gdi") continue;
        std::string text(64 << 10, '\0');
        std::ifstream f(list, std::ios::binary);
        f.read(text.data(), (std::streamsize)text.size());
        text.resize((size_t)std::max<std::streamsize>(f.gcount(), 0));
        text = Lower(text);
        for (const fs::path& other : files)
            if (other != list && other.parent_path() == list.parent_path() && text.find(NameOf(other)) != std::string::npos) tracks.insert(other);
    }
    return tracks;
}

// What tells one game from another: its ID; for a file that would have to be read through for that, itself
std::string KindOf(const fs::path& file)
{
    std::error_code ec;
    if (!LockedGame_Is(file) && Rom_IsFile(file) && !RomSet_IsDisc(file) && fs::file_size(file, ec) > kRomWhole) return Utf8(file);
    return Install_GameId(file);
}
std::string ShownName(const fs::path& file)
{
    const std::string title = Install_GameTitle(file);
    if (!title.empty()) return title;
    const fs::path root = FolderGame_Root(file);
    return Utf8(root.empty() ? file.filename() : root.filename());
}

// The one game among a level's game files. 0: there is none; else how many there are (1: `game` is it)
size_t OneOf(std::vector<fs::path> files, fs::path& game, std::string& names)
{
    const std::set<fs::path> tracks = TracksOf(files);
    std::erase_if(files, [&](const fs::path& f) { return tracks.count(f) != 0; });
    if (files.empty()) return 0;
    game = files.front();
    if (files.size() == 1) return 1;
    std::vector<fs::path> games;       // one file of each
    std::set<std::string> known;
    for (const fs::path& f : files)
    {
        const std::string id = games.size() < kMostCompared ? KindOf(f) : Utf8(f);
        if (!id.empty() && known.insert(id).second) games.push_back(f);
    }
    if (games.empty()) return 1;       // (none of them can be read: the first one's console says why)
    game = games.front();
    if (games.size() == 1) return 1;
    for (size_t i = 0; i < std::min<size_t>(games.size(), 3); i++) names += (i ? ", " : "") + ShownName(games[i]);
    if (games.size() > 3) names += ", ...";
    return games.size();
}

// Why nothing in it can be played, if one of the files tells: `files` are those that lie nearest
std::string WhyNone(const std::vector<fs::path>& files)
{
    for (const fs::path& f : files)
        if (NameOf(f) == "system.cnf" || NameOf(f) == "1st_read.bin")
            return "This is a disc's unpacked files. Where each one lay on the disc is lost that way, and the game asks for it, so it can't be played from them. "
                   "Take the disc's image instead (.cue, .gdi, .chd, .iso).";
    for (const fs::path& f : files)
    {
        std::string why = Rom_Unsupported(f).why;
        if (why.empty()) why = Rom_Instead(f);
        if (why.empty()) continue;
        why[0] = (char)std::toupper((unsigned char)why[0]);
        return why.back() == '.' ? why : why + ".";
    }
    return "There is no game in this folder that RecompArch knows.";
}

bool FindIn(const std::vector<fs::path>& given, fs::path& game, std::string& error)
{
    std::error_code ec;
    std::vector<fs::path> folders, files, near;
    for (const fs::path& g : given) (fs::is_directory(g, ec) ? folders : files).push_back(Plain(g));
    size_t looked = 0;
    // (level by level: the game itself lies above whatever its folder holds besides)
    for (int depth = 0; depth <= kDeepest + 1; depth++)
    {
        std::sort(files.begin(), files.end());
        if (near.size() < 200) near.insert(near.end(), files.begin(), files.begin() + (ptrdiff_t)std::min<size_t>(files.size(), 200));
        std::string names;
        std::vector<fs::path> games;
        std::copy_if(files.begin(), files.end(), std::back_inserter(games), FolderGame_IsGameFile);
        if (const size_t n = OneOf(std::move(games), game, names); n == 1) return true;
        else if (n > 1)
        {
            error = std::format("There are {} games in it ({}). Install them one at a time. Or add the folder under \"Game folders...\": then all of them are in the list.",
                                n > kMostCompared ? "many" : std::to_string(n), names);
            return false;
        }
        std::vector<fs::path> below;
        files.clear();
        for (const fs::path& dir : folders)
            for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
            {
                if (++looked > kMostLooked)
                {
                    error = "This folder holds too much to look for one game in it. Pick the game's own folder, or add this one under \"Game folders...\".";
                    return false;
                }
                std::error_code bad;
                const fs::file_type kind = it->symlink_status(bad).type();   // (a link to a folder isn't followed: it can lead round in circles)
                if (kind == fs::file_type::directory) below.push_back(it->path());
                else if (it->is_regular_file(bad)) files.push_back(it->path());
            }
        ec.clear();
        folders = std::move(below);
        if (files.empty() && folders.empty()) break;
    }
    error = WhyNone(near);
    return false;
}
}   // namespace

bool FolderGame_IsGameFile(const fs::path& p)
{
    const std::string ext = EndingOf(p), name = NameOf(p);
    static const char* const kExts[] = { ".iso", ".rvz", ".wia", ".wbfs", ".ciso", ".gcz", ".nfs", ".xiso", ".gcm" };
    for (const char* e : kExts)
        if (ext == e) return true;
    if (Rom_IsFile(p) || LockedGame_Is(p)) return true;   // (a small console's game, readable or encrypted)
    if (IsXboxProgram(p) || disc_folder::Is(p)) return true;
    // a commercial PlayStation 3 game's program or package: listed, so that the player reads why it can't be played (Rom_Instead)
    return (name == "eboot.bin" || ext == ".pkg") && !Rom_Instead(p).empty();
}

fs::path FolderGame_Root(const fs::path& mainFile)
{
    std::error_code ec;
    const fs::path file = Plain(mainFile), in = file.parent_path();
    const std::string name = NameOf(file), ending = EndingOf(file);
    if (IsXboxProgram(file) || name == "title.tmd") return in;
    if (name == "main.dol") return disc_folder::Is(file) ? in.parent_path() : fs::path();
    if (name == "eboot.bin")
    {
        if (NameOf(in) != "usrdir") return fs::is_directory(in / "sce_sys", ec) ? in : fs::path();
        const fs::path game = in.parent_path();
        return NameOf(game) == "ps3_game" ? game.parent_path() : game;
    }
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (c->folder && HasEnding(*c, ending))
            if (int up = c->folder(file); up > 0)
            {
                fs::path root = file;
                while (up-- > 0) root = root.parent_path();
                return root;
            }
    return {};
}

bool FolderGame_Find(const std::vector<fs::path>& given, fs::path& game, std::string& error)
{
    game.clear();
    error.clear();
    std::error_code ec;
    if (given.empty()) return error = "There is nothing in it.", false;
    if (given.size() == 1 && !fs::is_directory(given[0], ec)) return game = given[0], true;   // (whatever it is: the installer tells)
    try
    {
        if (FindIn(given, game, error)) return true;
        // (one of the folders inside a game's own: the game is beside it)
        const std::string name = NameOf(Plain(given[0]));
        for (const char* part : { "content", "meta", "files", "sce_sys", "trophy" })
            if (std::string why; given.size() == 1 && name == part && FindIn({ Plain(given[0]).parent_path() }, game, why)) return error.clear(), true;
    }
    catch (const std::exception&) { error = "This folder can't be read."; }
    game.clear();
    return false;
}

void FolderGames::Add(const fs::path& mainFile, const std::vector<fs::path>& scanned)
{
    const fs::path root = FolderGame_Root(mainFile), file = Plain(mainFile);
    if (root.empty()) return;
    if (IsXboxProgram(file) && std::any_of(scanned.begin(), scanned.end(), [&](const fs::path& s) { return Plain(s) == root; })) return;
    fs::path main = file;
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (c->folder && c->program && HasEnding(*c, EndingOf(file))) main = Plain(c->program(file));
    m_mains.emplace(root, main);
}

bool FolderGames::Holds(const fs::path& given) const
{
    if (m_mains.empty()) return false;
    const fs::path file = Plain(given);
    for (fs::path at = file.parent_path(); at.has_relative_path(); at = at.parent_path())
        if (const auto game = m_mains.find(at); game != m_mains.end() && game->second != file) return true;
    return false;
}
