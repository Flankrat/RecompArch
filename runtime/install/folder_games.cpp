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
// How many folders up the game's own begins, by the console that has such a main file (console, may be null); 0: nobody's
int FoldersUp(const fs::path& file, const RomConsole** console)
{
    const std::string ending = EndingOf(file);
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (c->folder && HasEnding(*c, ending))
            if (const int up = c->folder(file); up > 0)
            {
                if (console) *console = c;
                return up;
            }
    return 0;
}
bool IsXboxProgram(const fs::path& p) { const std::string name = NameOf(p); return name == "default.xex" || name == "default.xbe"; }

constexpr int kDeepest = 4;              // folders below the one that was picked: a PS3 disc's program is two down, and it may be packed in one or two more
constexpr size_t kMostCompared = 12;     // files of which it is asked whether they are the same game

// What tells one game from another: its ID; itself for a file that would have to be read through for that, and for a game's folder that can't
// be installed as it is (something else lies in it): it must not be passed over for that other thing
std::string KindOf(const fs::path& file, FolderSearch& watch)
{
    std::error_code ec;
    if (!LockedGame_Is(file) && Rom_IsFile(file) && !RomSet_IsDisc(file) && fs::file_size(file, ec) > kRomWhole) return Utf8(file);
    const std::string id = Install_GameId(file, nullptr, &watch.cancel);
    return id.empty() && !FolderGame_Root(file).empty() ? Utf8(file) : id;
}
std::string ShownName(const fs::path& file)
{
    const std::string title = Install_GameTitle(file);
    if (!title.empty()) return title;
    const fs::path root = FolderGame_Root(file);
    return Utf8(root.empty() ? file.filename() : root.filename());
}

// Leaves out the programs that belong to another one's folder (FolderGames::Holds). They are installed with it anyway
void LeaveOutParts(std::vector<fs::path>& files, const FolderSearch& watch)
{
    FolderGames whole;
    for (const fs::path& f : files)
        if (!watch.cancel) whole.Add(f);
    std::erase_if(files, [&](const fs::path& f) { return !watch.cancel && whole.Holds(f); });
}

// The one game among a level's game files. 0: there is none; else how many there are (1: `game` is it)
size_t OneOf(std::vector<fs::path> files, fs::path& game, std::string& names, FolderSearch& watch)
{
    const std::set<fs::path> tracks = FolderGame_Tracks(files, files, &watch.cancel);
    std::erase_if(files, [&](const fs::path& f) { return tracks.count(f) != 0; });
    LeaveOutParts(files, watch);
    if (watch.cancel) return 0;
    if (files.empty()) return 0;
    game = files.front();
    if (files.size() == 1) return 1;
    std::vector<fs::path> games;       // one file of each
    std::set<std::string> known;
    size_t asked = 0;                  // (asking opens a file: not thousands of them, also when none of them can be read)
    for (const fs::path& f : files)
    {
        const std::string id = asked++ < kMostCompared && !watch.cancel ? KindOf(f, watch) : Utf8(f);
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
std::string WhyNone(const std::vector<fs::path>& files, const FolderSearch& watch)
{
    for (const fs::path& f : files)
        if (NameOf(f) == "system.cnf" || NameOf(f) == "1st_read.bin")
            return "This is a disc's unpacked files. Where each one lay on the disc is lost that way, and the game asks for it, so it can't be played from them. "
                   "Take the disc's image instead (.cue, .gdi, .chd, .iso).";
    for (const fs::path& f : files)
        if (NameOf(f) == "umd_data.bin") return "This is a PSP disc's unpacked files, which can't be played. Take the disc's image instead (.iso, .cso, .chd).";
    for (const fs::path& f : files)
    {
        if (watch.cancel) break;
        std::string why = Rom_Unsupported(f).why;
        if (why.empty()) why = Rom_Instead(f);
        if (why.empty()) continue;
        why[0] = (char)std::toupper((unsigned char)why[0]);
        return why.back() == '.' ? why : why + ".";
    }
    return "There is no game in this folder that RecompArch knows.";
}

// A list of a game's discs (.m3u: one file's name a line, and lines that begin with #): the files it names, if they lie beside it or below. Every
// other file, and a list that names none: itself
std::vector<fs::path> DiscsOf(const fs::path& file)
{
    std::error_code ec;
    std::vector<fs::path> out;
    if (EndingOf(file) != ".m3u" || !fs::is_regular_file(file, ec)) return { file };
    std::ifstream f(file, std::ios::binary);
    for (std::string line; out.size() < 100 && std::getline(f, line);)
    {
        if (line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
        while (!line.empty() && (unsigned char)line.back() <= ' ') line.pop_back();
        if (line.empty() || line[0] == '#' || line.size() > 1000) continue;
        std::replace(line.begin(), line.end(), '\\', '/');
        try
        {
            const fs::path name(std::u8string(line.begin(), line.end()));
            if (name.is_absolute() || name.has_root_path() || std::find(name.begin(), name.end(), fs::path("..")) != name.end()) continue;
            if (fs::is_regular_file(file.parent_path() / name, ec)) out.push_back(file.parent_path() / name);
        }
        catch (const std::exception&) {}   // (a name that isn't UTF-8)
    }
    return out.empty() ? std::vector{ file } : out;
}

// The folders that belong to a game's own layout: what is in them lies as near as the folder around them
bool IsPartOfLayout(const fs::path& folder)
{
    const std::string name = NameOf(folder);
    return name == "sys" || name == "code" || name == "usrdir" || name == "ps3_game";
}

bool FindIn(const std::vector<fs::path>& given, fs::path& game, std::string& error, FolderSearch& watch)
{
    std::error_code ec;
    std::vector<fs::path> folders, files, near;
    for (const fs::path& g : given) (fs::is_directory(g, ec) ? folders : files).push_back(Plain(g));
    watch.looked = 0;
    std::string unread;   // the first folder that can't be read
    // (level by level: the game itself lies above whatever its folder holds besides)
    for (int depth = 0; depth <= kDeepest + 1; depth++)
    {
        std::sort(files.begin(), files.end());
        if (near.size() < 200) near.insert(near.end(), files.begin(), files.begin() + (ptrdiff_t)std::min<size_t>(files.size(), 200));
        std::string names;
        std::vector<fs::path> games;
        std::copy_if(files.begin(), files.end(), std::back_inserter(games), [&](const fs::path& f) { return !watch.cancel && FolderGame_IsGameFile(f); });
        const size_t n = OneOf(std::move(games), game, names, watch);
        if (watch.cancel) return false;
        if (n == 1) return true;
        else if (n > 1)
        {
            error = std::format("There are {} games in it ({}). Install them one at a time. Or add the folder under \"Game folders...\": then all of them are in the list.",
                                n > kMostCompared ? "many" : std::to_string(n), names);
            return false;
        }
        std::vector<fs::path> below;
        files.clear();
        for (size_t i = 0; i < folders.size(); i++)   // (it can grow meanwhile)
        {
            const fs::path dir = folders[i];
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            {
                if (watch.cancel) return false;
                if (++watch.looked > kFolderGameMostLooked)
                {
                    error = "This folder holds too much to look for one game in it. Pick the game's own folder, or add this one under \"Game folders...\".";
                    return false;
                }
                std::error_code bad;
                const fs::file_type kind = it->symlink_status(bad).type();   // (a link to a folder isn't followed: it can lead round in circles)
                if (kind == fs::file_type::directory && FolderGame_IsLeftover(it->path())) continue;
                if (kind == fs::file_type::directory) (IsPartOfLayout(it->path()) ? folders : below).push_back(it->path());
                else if (it->is_regular_file(bad)) files.push_back(it->path());
            }
            if (ec && unread.empty()) unread = Utf8(dir);
            ec.clear();
        }
        folders = std::move(below);
        if (files.empty() && folders.empty()) break;
    }
    if (unread.empty()) error = WhyNone(near, watch);
    else if (near.empty()) error = "This folder can't be read: " + unread + ". Its drive may not answer, or you don't have the right to open it.";
    else error = WhyNone(near, watch) + " One folder in it can't be read: " + unread + ".";
    return false;
}
}   // namespace

bool FolderGame_IsLeftover(const fs::path& folder)
{
    const std::string name = NameOf(folder);
    return name.ends_with(".partial") || (name.ends_with(".old") && NameOf(folder.parent_path()) == "game");
}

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
    const std::string name = NameOf(file);
    if (IsXboxProgram(file) || name == "title.tmd") return in;
    if (name == "main.dol") return disc_folder::Is(file) ? in.parent_path() : fs::path();
    if (name == "eboot.bin")
    {
        if (NameOf(in) != "usrdir") return fs::is_directory(in / "sce_sys", ec) ? in : fs::path();
        const fs::path game = in.parent_path();
        return NameOf(game) == "ps3_game" ? game.parent_path() : game;
    }
    fs::path root = file;
    for (int up = FoldersUp(file, nullptr); up > 0; up--) root = root.parent_path();
    return root == file ? fs::path() : root;
}

std::set<fs::path> FolderGame_Tracks(const std::vector<fs::path>& lists, const std::vector<fs::path>& files, const std::atomic<bool>* cancel)
{
    std::set<fs::path> tracks;
    std::map<fs::path, std::vector<fs::path>> beside;   // (each list is read and compared with every file in its folder)
    for (const fs::path& f : files) beside[f.parent_path()].push_back(f);
    for (const fs::path& list : lists)
    {
        if (cancel && *cancel) break;
        const std::string ending = EndingOf(list);
        if (ending != ".cue" && ending != ".gdi") continue;
        const auto others = beside.find(list.parent_path());
        if (others == beside.end()) continue;
        std::string text(64 << 10, '\0');
        std::ifstream f(list, std::ios::binary);
        f.read(text.data(), (std::streamsize)text.size());
        text.resize((size_t)std::max<std::streamsize>(f.gcount(), 0));
        text = Lower(text);
        for (const fs::path& other : others->second)
            if (other != list && text.find(NameOf(other)) != std::string::npos) tracks.insert(other);
    }
    return tracks;
}

bool FolderGame_Find(const std::vector<fs::path>& asked, fs::path& game, std::string& error, FolderSearch* watching)
{
    FolderSearch nobody;
    FolderSearch& watch = watching ? *watching : nobody;
    game.clear();
    error.clear();
    std::error_code ec;
    std::vector<fs::path> given;
    for (const fs::path& g : asked)
        for (const fs::path& file : DiscsOf(g)) given.push_back(file);
    if (given.empty()) return error = "There is nothing in it.", false;
    if (given.size() == 1 && !fs::is_directory(given[0], ec)) return game = given[0], true;   // (whatever it is: the installer tells)
    try
    {
        if (FindIn(given, game, error, watch)) return true;
        // (one of the folders inside a game's own: the game is beside it)
        const std::string name = NameOf(Plain(given[0]));
        for (const char* part : { "content", "meta", "files", "sce_sys", "trophy" })
            if (std::string why; given.size() == 1 && name == part && !watch.cancel && FindIn({ Plain(given[0]).parent_path() }, game, why, watch)) return error.clear(), true;
    }
    catch (const std::exception&) { error = "This folder can't be read."; }
    if (watch.cancel) error.clear();
    game.clear();
    return false;
}

void FolderGames::Add(const fs::path& mainFile)
{
    const fs::path root = FolderGame_Root(mainFile), file = Plain(mainFile);
    if (root.empty()) return;
    fs::path main = file;
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (c->folder && c->program && HasEnding(*c, EndingOf(file))) main = Plain(c->program(file));
    if (!m_roots.emplace(main, root).second) return;   // (its second program: known already)
    // the subfolders that are surely this game's: the one its main file lies in, and those its console has beside that one. (An Xbox or Vita
    // game's program lies in the folder itself, and its other folders have any name)
    std::vector<fs::path> own;
    if (const fs::path first = *main.lexically_relative(root).begin(); first != main.filename())
    {
        own.push_back(root / first);
        const std::string in = NameOf(first);
        if (in == "sys") own.push_back(root / "files");
        if (in == "code") own.push_back(root / "content"), own.push_back(root / "meta");
        if (in == "ps3_game") own.push_back(root / "PS3_UPDATE"), own.push_back(root / "PS3_EXTRA");
    }
    else if (NameOf(file) == "eboot.bin") own.push_back(root / "sce_sys"), own.push_back(root / "sce_module");
    for (const fs::path& o : own) m_own[o].push_back(main);
    if (const RomConsole* c = nullptr; own.empty() && FoldersUp(main, &c) == 1) m_whole[root] = { main, c };
}

// Two programs with the same name and the same bytes
static bool SameProgram(const fs::path& a, const fs::path& b)
{
    std::error_code ec, ed;
    if (NameOf(a) != NameOf(b) || fs::file_size(a, ec) != fs::file_size(b, ed) || ec || ed) return false;
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    std::vector<char> ba(1 << 20), bb(1 << 20);
    while (fa && fb)
    {
        fa.read(ba.data(), (std::streamsize)ba.size()), fb.read(bb.data(), (std::streamsize)bb.size());
        if (fa.gcount() != fb.gcount() || !std::equal(ba.begin(), ba.begin() + (ptrdiff_t)fa.gcount(), bb.begin())) return false;
    }
    return fa.eof() && fb.eof();
}

bool FolderGames::Holds(const fs::path& given) const
{
    if (m_roots.empty()) return false;
    const fs::path file = Plain(given);
    for (fs::path at = file.parent_path(); at.has_relative_path(); at = at.parent_path())
        if (const auto own = m_own.find(at); own != m_own.end())
            for (const fs::path& main : own->second)
                if (main != file) return true;
    // that console's other programs in a folder that is one game's alone (a PSP's .prx files beside its EBOOT.PBP), unless they have one of their own
    for (fs::path at = file.parent_path(); at.has_relative_path(); at = at.parent_path())
        if (const auto whole = m_whole.find(at); whole != m_whole.end() && whole->second.main != file)
            if (const RomConsole& c = *whole->second.console; HasEnding(c, EndingOf(file)) && c.folder(file) <= 0) return true;
    // a whole second copy of a game inside its folder (The Wonderful 101 has one), beside its own subfolders
    if (const auto copy = m_roots.find(file); copy != m_roots.end())
        for (const auto& [main, root] : m_roots)
            if (main != file && root != copy->second && std::mismatch(root.begin(), root.end(), copy->second.begin(), copy->second.end()).first == root.end() && SameProgram(main, file))
                return true;
    return false;
}
