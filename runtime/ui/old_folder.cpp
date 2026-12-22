// SPDX-License-Identifier: GPL-3.0-or-later
// Bringing an older RecompArch folder's data over (old_folder.h). Paths inside a RecompArch folder
// are stored relative to it (config.cpp WritePath), so a copy needs no rewriting; folders of disc
// images outside it are picked again in "Game folders...".
#include "old_folder.h"
#include "../hw/gci_folder.h"
#include "../log.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
// What in a data folder is the player's. Everything else in a portable folder is the program's
// (its files come with the new install) or is made again (shader cache, compiled objects, dumps).
constexpr const char* kItems[] = {
    "config.ini", "games", "game", "controllers", "profiles", "covers", "library_art", "library.txt",
    "gba", "nand", "saves", "saves_waiting", "save_backups", "shaders", "textures", "mods", "gecko", "screenshots",
    "skylanders", "infinity", "keys", "postprocess.ini", "retroachievements.ini",
};

// Settings files at the top of the folder. The program writes config.ini on its first start, so the
// new folder already has one: the old folder's takes its place, and the new one is kept beside it
// as <name>.before-import. Everything else that is already there stays.
constexpr const char* kSettings[] = { "config.ini", "library.txt", "postprocess.ini", "retroachievements.ini" };

// A save on its way in is put together under its name and this, then renamed: a copy that was stopped
// never looks like a save.
constexpr const char* kStage = ".recomparch-import";

struct File
{
    fs::path rel;
    uint64_t size;
};

// Files that belong together and come over whole or not at all: a save, a save backup, the contents of
// an installed Wii title. If anything of it is here already, all of the old one is left out.
struct Unit
{
    fs::path root;                    // its folder, or its one file
    bool save = false;                // named when it is left out
    std::vector<File> files;          // inside root
    std::vector<fs::path> dirs;       // folders inside root (a save may hold empty ones)
    std::vector<File> beside;         // old card images (<ID>_A.raw) next to a memory card's folder, part of it
    std::vector<std::string> codes;   // the games it is of (four letters), where that shows
    std::string unread;               // what of it can't be read (then it isn't copied)
};

struct Found
{
    std::vector<File> loose;            // decided file by file
    std::map<fs::path, Unit> units;     // by root
    std::vector<std::string> unread;    // folders, files and links that can't be read, with the reason
};

std::string U8(const fs::path& p)
{
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
}

bool IsSettings(const fs::path& rel)
{
    for (const char* name : kSettings)
        if (rel == name) return true;
    return false;
}

bool SameContent(const fs::path& a, const fs::path& b)
{
    std::error_code e1, e2;
    if (fs::file_size(a, e1) != fs::file_size(b, e2) || e1 || e2) return false;
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb) return false;
    std::vector<char> ba(1 << 16), bb(1 << 16);
    while (true)
    {
        fa.read(ba.data(), (std::streamsize)ba.size());
        fb.read(bb.data(), (std::streamsize)bb.size());
        if (fa.bad() || fb.bad() || fa.gcount() != fb.gcount()) return false;
        if (!std::equal(ba.begin(), ba.begin() + fa.gcount(), bb.begin())) return false;
        if (fa.gcount() < (std::streamsize)ba.size()) return true;
    }
}

// Something is at p, be it a link that leads nowhere now (a save on a disk that isn't connected) or
// something that can't be looked at
bool Taken(const fs::path& p)
{
    std::error_code ec;
    return fs::symlink_status(p, ec).type() != fs::file_type::not_found;
}

std::vector<std::string> Parts(const fs::path& rel)
{
    std::vector<std::string> out;
    for (const fs::path& p : rel) out.push_back(U8(p));
    return out;
}

fs::path First(const fs::path& rel, size_t count)
{
    fs::path out;
    for (const fs::path& p : rel)
        if (count-- > 0) out /= p;
        else break;
    return out;
}

// A Wii title's folder name ("52535045") as the game's four letters; empty: not a game's
std::string TitleCode(const std::string& hex)
{
    std::string code;
    if (hex.size() != 8) return code;
    for (size_t i = 0; i < 8; i += 2)
    {
        if (!std::isxdigit((unsigned char)hex[i]) || !std::isxdigit((unsigned char)hex[i + 1])) return {};
        const int c = std::stoi(hex.substr(i, 2), nullptr, 16);
        if (c >= 0x80 || !std::isalnum(c)) return {};
        code += (char)c;
    }
    return code;
}

// What a path belongs to: the root of its unit and whether that is a save; an empty root: to nothing,
// it is decided for itself. beside: it isn't inside the root but next to it.
struct Place
{
    fs::path root;
    bool save = false;
    bool beside = false;
};

Place PlaceOf(const fs::path& rel)
{
    const std::vector<std::string> c = Parts(rel);
    const size_t n = c.size();
    // the hub keeps each game's data in games/<game>, a program of one game in the data folder itself
    const size_t p = n > 2 && c[0] == "games" ? 2 : 0;
    const std::string& top = c[p];
    if (p == 0 && top == "saves_waiting" && n >= 2) return { First(rel, 2), true };
    if (p == 0 && ((top == "gba" && n == 3 && c[1] == "saves") || ((top == "skylanders" || top == "infinity") && n >= 2)))
        return { rel, true };
    if (c.back() == "sd.raw") return { rel, true };   // (the Wii's SD card, dev_sdio.cpp)
    if (top == "saves") return { First(rel, p + 1), true };
    if (top == "save_backups" && n >= p + 3) return { First(rel, p + 3) };
    if (top != "nand" || n < p + 2) return {};
    // (data..., also the ones the save import put aside)
    if (c[p + 1] == "title") return n >= p + 5 ? Place{ First(rel, p + 5), c[p + 4].starts_with("data") } : Place{};
    if (c[p + 1] == "memcard")
    {
        // one card per region: its folder, and an image an older version kept beside it, whose saves
        // the game adds to the folder's when it starts (hw/exi.cpp)
        if (n == p + 3 && c[p + 2].size() > 4 && c[p + 2].find(".raw") != std::string::npos)
            return { First(rel, p + 2) / gci::RegionFolder(c[p + 2]), true, true };
        return n >= p + 3 ? Place{ First(rel, p + 3), true } : Place{};
    }
    // system settings, the shared contents, the Miis (shared2)
    return { First(rel, p + 2), c[p + 1] == "shared2" };
}

// Goes through one item. Links are followed (a big game's folder on another disk); one that leads
// nowhere, out of a sandbox's sight or back to a folder it is in is named, as is what can't be read.
class Walker
{
public:
    Walker(const fs::path& from, Found& out) : m_from(from), m_out(out) {}

    void Item(const fs::path& rel)
    {
        std::error_code ec;
        const fs::file_type type = fs::symlink_status(m_from / rel, ec).type();
        if (type != fs::file_type::not_found) Visit(rel);
    }

private:
    void Unread(const fs::path& rel, const std::string& why)
    {
        const std::string text = U8(rel) + ": " + why;
        const Place at = PlaceOf(rel);
        if (at.root.empty()) { m_out.unread.push_back(text); return; }
        Unit& u = UnitOf(at);
        if (u.unread.empty()) u.unread = text;
    }

    Unit& UnitOf(const Place& at)
    {
        Unit& u = m_out.units[at.root];
        u.root = at.root;
        u.save = at.save;
        return u;
    }

    void Visit(const fs::path& rel)
    {
        const fs::path at = m_from / rel;
        std::error_code ec;
        const bool link = fs::is_symlink(fs::symlink_status(at, ec));
        const fs::file_status status = fs::status(at, ec);
        if (link && !fs::exists(status))
            return Unread(rel, "a link to something that isn't there or can't be seen from here");
        if (fs::is_directory(status)) return Folder(rel, link);
        if (!fs::is_regular_file(status))
        {
            if (ec) Unread(rel, "can't be read (" + ec.message() + ")");
            else Unread(rel, "neither a file nor a folder");
            return;
        }
        const uint64_t size = fs::file_size(at, ec);
        if (ec) return Unread(rel, "can't be read (" + ec.message() + ")");
        const Place place = PlaceOf(rel);
        if (place.root.empty()) { m_out.loose.push_back({ rel, size }); return; }
        Unit& u = UnitOf(place);
        (place.beside ? u.beside : u.files).push_back({ rel, size });
    }

    void Folder(const fs::path& rel, bool link)
    {
        std::error_code ec;
        const fs::path real = fs::canonical(m_from / rel, ec);
        if (ec) return Unread(rel, "can't be read (" + ec.message() + ")");
        if (link && std::find(m_inside.begin(), m_inside.end(), real) != m_inside.end())
            return Unread(rel, "a link back to a folder it is in");
        if (const Place at = PlaceOf(rel); !at.root.empty() && at.root != rel) UnitOf(at).dirs.push_back(rel);
        std::vector<fs::path> names;
        auto it = fs::directory_iterator(m_from / rel, ec);
        for (; !ec && it != fs::directory_iterator(); it.increment(ec)) names.push_back(it->path().filename());
        if (ec) Unread(rel, "can't be read (" + ec.message() + ")");   // (what was listed still comes)
        std::sort(names.begin(), names.end());
        m_inside.push_back(real);
        for (const fs::path& name : names)
        {
            // games/<game>/build: compiled objects, made again
            if (name == "build" && rel.parent_path() == "games") continue;
            if (U8(name).ends_with(kStage)) continue;   // (left by an import that was ended)
            Visit(rel / name);
        }
        m_inside.pop_back();
    }

    const fs::path m_from;
    Found& m_out;
    std::vector<fs::path> m_inside;   // the real paths of the folders being gone through
};

// The games a save is of. A card's saves say it themselves (a .gci file begins with the game's code).
void FindCodes(const fs::path& base, Unit& u)
{
    auto add = [&](const std::string& code) {
        if (code.size() == 4 && std::find(u.codes.begin(), u.codes.end(), code) == u.codes.end()) u.codes.push_back(code);
    };
    const std::vector<std::string> c = Parts(u.root);
    if (!u.save || c.size() < 2) return;
    if (c[0] == "saves_waiting") return add(c[1]);
    if (c.size() >= 4 && c.back() == "data") return add(TitleCode(c[c.size() - 2]));
    if (c[c.size() - 2] != "memcard") return;
    for (const File& f : u.beside) add(U8(f.rel.filename()).substr(0, 4));
    for (const File& f : u.files)
    {
        std::string code(4, '\0');
        if (std::ifstream(base / f.rel, std::ios::binary).read(code.data(), 4)) add(code);
    }
}

bool HasFiles(const Unit& u) { return !u.files.empty() || !u.beside.empty() || !u.unread.empty(); }

// The same files with the same content in both
bool SameUnit(const fs::path& a, const Unit& ua, const fs::path& b, const Unit& ub)
{
    if (!ua.unread.empty() || !ub.unread.empty()) return false;
    for (auto [la, lb] : { std::pair{ &ua.files, &ub.files }, std::pair{ &ua.beside, &ub.beside } })
    {
        if (la->size() != lb->size()) return false;
        // (both sorted the same way: Walker goes by name)
        for (size_t i = 0; i < la->size(); i++)
            if ((*la)[i].rel != (*lb)[i].rel || !SameContent(a / (*la)[i].rel, b / (*lb)[i].rel)) return false;
    }
    return true;
}

// Removes folders that hold nothing but folders; false when there is anything else
bool RemoveEmptyFolders(const fs::path& dir)
{
    std::error_code ec;
    if (!Taken(dir)) return true;
    if (fs::symlink_status(dir, ec).type() != fs::file_type::directory) return false;
    std::vector<fs::path> inside;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) inside.push_back(it->path());
    if (ec) return false;
    for (const fs::path& p : inside)
        if (!RemoveEmptyFolders(p)) return false;
    return fs::remove(dir, ec);   // (never removes a folder with something in it)
}

// For the player: whose save, and where it is
std::string NameOf(const Unit& u)
{
    std::string s = u.codes.empty() ? "" : "save of ";
    for (size_t i = 0; i < u.codes.size(); i++) s += (i ? ", " : "") + u.codes[i];
    return s.empty() ? U8(u.root) : s + " (" + U8(u.root) + ")";
}

class Importer
{
public:
    Importer(const fs::path& from, const fs::path& to, OldFolderProgress& progress, OldFolderResult& r)
        : m_from(from), m_to(to), m_progress(progress), m_r(r)
    {
    }

    void Run()
    {
        Plan();
        if (m_progress.cancel) return Stopped();
        uint64_t total = 0;
        for (const File& f : m_files) total += f.size;
        for (const Unit* u : m_units)
            for (const auto* list : { &u->files, &u->beside })
                for (const File& f : *list) total += f.size;
        m_progress.total = total;
        std::error_code ec;
        const fs::space_info space = fs::space(m_to, ec);
        if (!ec && space.available < total)
        {
            m_r.error = "Not enough free space: " + std::to_string((total >> 20) + 1) + " MB are needed.";
            return;
        }
        // saves first: if the copy is stopped, what is most worth having is in
        for (const Unit* u : m_units)
        {
            if (m_progress.cancel) return Stopped();
            CopyUnit(*u);
        }
        for (const File& f : m_files)
        {
            if (m_progress.cancel) return Stopped();
            CopyLoose(f);
        }
        if (m_r.failed) m_r.error = std::to_string(m_r.failed) + " files, folders or saves couldn't be copied.";
    }

private:
    void Stopped() { m_r.error = "Stopped. What was copied stays; bringing the folder in again copies the rest."; }

    void Note(const std::string& text)
    {
        LOG_WARN("old folder: {}", text);
        m_r.notes.push_back(text);
    }

    void Failed(const std::string& text)
    {
        m_r.failed++;
        Note("Not copied: " + text);
    }

    // The saves of the data folder: for "is it here", and for which games have one
    void LookAtOurs()
    {
        Walker walk(m_to, m_ours);
        std::error_code ec;
        for (const char* item : { "nand", "saves", "saves_waiting", "save_backups" }) walk.Item(item);
        std::vector<fs::path> games;
        for (auto it = fs::directory_iterator(m_to / "games", ec); !ec && it != fs::directory_iterator(); it.increment(ec))
            games.push_back("games" / it->path().filename());
        for (const fs::path& game : games)
            for (const char* item : { "nand", "saves", "save_backups" }) walk.Item(game / item);
        for (auto& [root, u] : m_ours.units) FindCodes(m_to, u);
    }

    // A save of the same game elsewhere in the data folder that would meet this one: the saves in
    // saves_waiting go into the game's own when it starts, and replace what is there
    // (SaveImport_TakeWaiting). One that is the old folder's own (an import before this one brought
    // it) is no reason: both were there together before.
    const Unit* Meets(const Unit& u) const
    {
        const bool waiting = *u.root.begin() == "saves_waiting";
        for (const std::string& code : u.codes)
            for (const auto& [root, ours] : m_ours.units)
            {
                if ((*root.begin() == "saves_waiting") == waiting || !HasFiles(ours)) continue;
                if (std::find(ours.codes.begin(), ours.codes.end(), code) == ours.codes.end()) continue;
                const auto theirs = m_old.units.find(root);
                if (theirs == m_old.units.end() || !SameUnit(m_from, theirs->second, m_to, ours)) return &ours;
            }
        return nullptr;
    }

    void Plan()
    {
        Walker walk(m_from, m_old);
        for (const char* item : kItems) walk.Item(item);
        // the functions found while playing, one list per game
        std::error_code ec;
        std::vector<fs::path> names;
        for (auto it = fs::directory_iterator(m_from, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
            if (U8(it->path().filename()).starts_with("recomp_discovered_")) names.push_back(it->path().filename());
        if (ec) m_old.unread.push_back("the folder itself: can't be read (" + ec.message() + ")");
        for (const fs::path& name : names) walk.Item(name);
        for (const std::string& what : m_old.unread) Failed(what);
        LookAtOurs();

        for (auto& [root, u] : m_old.units)
        {
            if (m_progress.cancel) return;
            FindCodes(m_from, u);
            if (!HasFiles(u)) continue;
            const int count = (int)(u.files.size() + u.beside.size());
            const auto ours = m_ours.units.find(root);
            // (a unit of one file: LookAtOurs goes through folders of saves only)
            const bool single = u.files.size() == 1 && u.files[0].rel == root;
            const bool here = single ? Taken(m_to / root)
                                     : (ours != m_ours.units.end() && HasFiles(ours->second)) || !OnlyFolders(m_to / root);
            if (here)
            {
                m_r.kept += count;
                const bool same = u.unread.empty() &&
                                  (single ? SameContent(m_from / root, m_to / root)
                                          : ours != m_ours.units.end() && SameUnit(m_from, u, m_to, ours->second));
                if (u.save && !same) Left(u, "this program has its own");
                else if (!u.unread.empty()) Failed(u.unread);
            }
            else if (!u.unread.empty())
                Failed(u.unread.starts_with(U8(root) + ": ") ? u.unread
                                                            : NameOf(u) + ", because part of it can't be read: " + u.unread);
            else if (const Unit* other = Meets(u))
            {
                m_r.kept += count;
                Left(u, "this program has another save of this game in " + U8(other->root));
            }
            else m_units.push_back(&u);
        }
        for (const File& f : m_old.loose)
        {
            const fs::path dst = m_to / f.rel;
            if (!Taken(dst)) { m_files.push_back(f); continue; }
            if (IsSettings(f.rel) && !SameContent(m_from / f.rel, dst))
            {
                // (a second import leaves the first one's .before-import alone, and this file with it;
                // the same content in both: the first one was ended before it replaced this file)
                if (!Taken(Before(dst)) || SameContent(Before(dst), dst)) { m_files.push_back(f); continue; }
                Note(U8(f.rel) + ": the one here stays (an older folder's settings were brought in before)");
            }
            m_r.kept++;
        }
    }

    void Left(const Unit& u, const std::string& why)
    {
        m_r.savesLeft++;
        Note("Left out: " + NameOf(u) + ": " + why);
    }

    static fs::path Before(fs::path p) { return p += ".before-import"; }

    static bool OnlyFolders(const fs::path& dir)
    {
        std::error_code ec;
        const fs::file_type type = fs::symlink_status(dir, ec).type();
        if (type == fs::file_type::not_found) return true;
        if (type != fs::file_type::directory) return false;
        auto it = fs::recursive_directory_iterator(dir, ec);
        for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        {
            std::error_code e2;
            if (it->symlink_status(e2).type() != fs::file_type::directory) return false;
        }
        return !ec;
    }

    // Under another name first, so a stopped or failed copy is never taken for the file. replace: a
    // settings file; anything else that appeared meanwhile stays.
    bool CopyFile(const fs::path& src, const fs::path& dst, bool replace, std::error_code& ec)
    {
        fs::create_directories(dst.parent_path(), ec);
        fs::path part = dst;
        part += ".part";
        fs::copy_file(src, part, fs::copy_options::overwrite_existing, ec);
        if (!ec && !replace && Taken(dst)) ec = std::make_error_code(std::errc::file_exists);
        if (!ec) fs::rename(part, dst, ec);
        std::error_code e2;
        if (ec) fs::remove(part, e2);
        return !ec;
    }

    void CopyLoose(const File& f)
    {
        std::error_code ec;
        const fs::path dst = m_to / f.rel;
        const bool replace = IsSettings(f.rel) && Taken(dst);
        if (replace) fs::copy_file(dst, Before(dst), fs::copy_options::overwrite_existing, ec);
        if (!ec && CopyFile(m_from / f.rel, dst, replace, ec)) m_r.copied++;
        else Failed(U8(f.rel) + ": " + ec.message());
        m_progress.done += f.size;
    }

    void CopyUnit(const Unit& u)
    {
        std::error_code ec;
        const fs::path dst = m_to / u.root;
        if (u.files.size() == 1 && u.files[0].rel == u.root)
        {
            if (CopyFile(m_from / u.root, dst, false, ec)) m_r.copied++;
            else Failed(NameOf(u) + ": " + ec.message());
            m_progress.done += u.files[0].size;
            return;
        }
        fs::path stage = dst;
        stage += kStage;
        const uint64_t before = m_progress.done;
        std::string what;
        fs::remove_all(stage, ec);   // (left by an import that was ended)
        auto step = [&](const fs::path& rel, auto&& action) {
            if (ec || m_progress.cancel) return;
            action();
            if (ec) what = U8(rel) + ": " + ec.message();
        };
        step(u.root, [&] { fs::create_directories(stage, ec); });
        for (const fs::path& d : u.dirs)
            step(d, [&] { fs::create_directories(stage / d.lexically_relative(u.root), ec); });
        for (const File& f : u.files)
            step(f.rel, [&] {
                const fs::path at = stage / f.rel.lexically_relative(u.root);
                fs::create_directories(at.parent_path(), ec);
                if (!ec) fs::copy_file(m_from / f.rel, at, ec);
                m_progress.done += f.size;
            });
        std::error_code e2;
        if (ec || m_progress.cancel)
        {
            fs::remove_all(stage, e2);
            m_progress.done = before;
            if (ec) Failed(NameOf(u) + ": " + what);
            return;
        }
        // all of it is there: in one step to its place, unless something is in it by now
        if (u.files.empty()) fs::remove_all(stage, e2);
        else if (!RemoveEmptyFolders(dst)) ec = std::make_error_code(std::errc::file_exists);
        else fs::rename(stage, dst, ec);
        if (ec)
        {
            fs::remove_all(stage, e2);
            return Failed(NameOf(u) + ": " + ec.message());
        }
        m_r.copied += (int)u.files.size();
        for (const File& f : u.beside)
        {
            if (CopyFile(m_from / f.rel, m_to / f.rel, false, ec)) m_r.copied++;
            else Failed(U8(f.rel) + ": " + ec.message());
            m_progress.done += f.size;
        }
    }

    const fs::path m_from, m_to;
    OldFolderProgress& m_progress;
    OldFolderResult& m_r;
    Found m_old, m_ours;
    std::vector<const Unit*> m_units;   // to copy
    std::vector<File> m_files;          // to copy
};
}

bool OldFolder_Looks(const fs::path& from)
{
    std::error_code ec;
    return fs::is_regular_file(from / "config.ini", ec) || fs::is_directory(from / "games", ec) ||
           fs::is_regular_file(from / "library.txt", ec);
}

OldFolderResult OldFolder_Import(const fs::path& from, const fs::path& to, OldFolderProgress& progress,
                                 bool gameRunning)
{
    OldFolderResult r;
    std::error_code ec;
    if (gameRunning)
        r.error = "A game is running. Close it first: its saves and settings may change while they are copied.";
    else if (fs::equivalent(from, to, ec))
        r.error = "That is the folder this program already uses.";
    else if (!OldFolder_Looks(from))
        r.error = "That folder holds no RecompArch data (no config.ini, games folder or game folder list). "
                  "Pick the RecompArch folder itself.";
    else Importer(from, to, progress, r).Run();
    LOG_INFO("old folder: {} -> {}: {} copied, {} already there, {} saves left out, {} failed{}{}", U8(from), U8(to),
             r.copied, r.kept, r.savesLeft, r.failed, r.error.empty() ? "" : "; ", r.error);
    return r;
}
