// SPDX-License-Identifier: GPL-3.0-or-later
// The shared "find this game's licence" step (game_licence.h).
#include "game_licence.h"
#include <fstream>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

void GameLicence_Wipe(std::vector<uint8_t>& licence)
{
    volatile uint8_t* p = licence.data();   // volatile: the compiler may not drop the overwrite
    for (size_t i = 0; i < licence.size(); i++) p[i] = 0;
    licence.clear();
}

namespace
{
// An entry the search must not go into or open: a symbolic link, anything that is neither a folder nor a plain file,
// and on Windows every reparse point that leads somewhere else (junctions and mount points are folders there, not
// symlinks, for std::filesystem). Cloud placeholders (OneDrive) are reparse points too but lead nowhere else: kept.
bool IsLink(const fs::directory_entry& e)
{
    std::error_code ec;
    const fs::file_type t = e.symlink_status(ec).type();
    if (ec || (t != fs::file_type::directory && t != fs::file_type::regular)) return true;
#ifdef _WIN32
    WIN32_FIND_DATAW d;
    const HANDLE h = FindFirstFileW(e.path().c_str(), &d);   // the entry itself (no wildcard): its attributes and reparse tag
    if (h == INVALID_HANDLE_VALUE) return true;
    FindClose(h);
    if ((d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(d.dwReserved0)) return true;
#endif
    return false;
}

// A file of a licence's size, read whole (false: another size, unreadable, a folder or a link)
bool ReadCandidate(const GameLicenceKind& kind, const fs::path& p, std::vector<uint8_t>& out)
{
    std::error_code ec;
    if (fs::is_symlink(p, ec) || !fs::is_regular_file(p, ec)) return false;
    const uintmax_t size = fs::file_size(p, ec);
    if (ec || size < kind.size_min || size > kind.size_max) return false;
    std::ifstream f;
    f.rdbuf()->pubsetbuf(nullptr, 0);   // (before it is opened: the licence goes straight into `out`, not through a buffer nobody wipes)
    f.open(p, std::ios::binary);
    if (!f) return false;
    out.assign((size_t)size, 0);
    f.read((char*)out.data(), (std::streamsize)size);
    if ((size_t)f.gcount() != size) { GameLicence_Wipe(out); return false; }
    return true;
}

// This file, if it is the game's licence
bool Matches(const GameLicenceKind& kind, const fs::path& p, const std::string& content_id, std::vector<uint8_t>& out)
{
    std::vector<uint8_t> b;
    if (!ReadCandidate(kind, p, b)) return false;
    if (!content_id.empty() && kind.content_id(b) == content_id)
    {
        out = std::move(b);
        return true;
    }
    GameLicence_Wipe(b);
    return false;
}

// Looks through a folder (depth levels below it), skipping `skip` (already searched); counts every entry against `left`
bool Search(const GameLicenceKind& kind, const fs::path& folder, int depth, const fs::path& skip, const std::string& content_id,
            int& left, std::vector<uint8_t>& out, fs::path* where)
{
    std::error_code ec;
    if (folder.empty() || !fs::is_directory(folder, ec)) return false;
    fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec))
    {
        // every entry counts (folders and links too), so a tree of many empty folders can't be walked to its end
        if (--left < 0) return false;
        std::error_code fe;
        if (!skip.empty() && fs::equivalent(it->path(), skip, fe))
        {
            it.disable_recursion_pending();   // searched already ("inside")
            continue;
        }
        if (IsLink(*it))
        {
            it.disable_recursion_pending();   // never follow a link (it may lead anywhere on the disk)
            continue;
        }
        if (it.depth() >= depth - 1) it.disable_recursion_pending();
        if (!it->is_regular_file(fe)) continue;
        if (Matches(kind, it->path(), content_id, out))
        {
            if (where) *where = it->path();
            return true;
        }
    }
    return false;
}
}   // namespace

LicenceFind GameLicence_Find(const GameLicenceKind& kind, const fs::path& picked, const std::string& content_id,
                             std::vector<uint8_t>& out, fs::path* where, const LicenceSearchLimits& limits)
{
    GameLicence_Wipe(out);
    if (content_id.empty()) return LicenceFind::NotFound;
    std::error_code ec;
    int left = limits.files;
    const fs::path chosen = fs::absolute(picked, ec);
    const bool folder = fs::is_directory(chosen, ec);
    // 1. inside what was picked
    if (folder && Search(kind, chosen, limits.depth_inside, {}, content_id, left, out, where)) return LicenceFind::Found;
    // 2. beside it: the folder it lies in (not into what was searched already), then a "license" folder next to that
    const fs::path parent = chosen.parent_path();
    if (Search(kind, parent, limits.depth_beside, folder ? chosen : fs::path(), content_id, left, out, where)) return LicenceFind::Found;
    std::vector<fs::path> done;
    for (const char* name : { "license", "licence", "LICENSE" })
    {
        const fs::path keep = parent.parent_path() / name;
        bool again = fs::equivalent(keep, parent, ec);   // (on Windows "license" and "LICENSE" are one folder)
        for (const fs::path& d : done) again = again || fs::equivalent(keep, d, ec);
        if (again) continue;
        done.push_back(keep);
        if (Search(kind, keep, limits.depth_beside, {}, content_id, left, out, where)) return LicenceFind::Found;
    }
    return LicenceFind::NotFound;
}

LicenceFind GameLicence_Check(const GameLicenceKind& kind, const fs::path& file, const std::string& content_id, std::vector<uint8_t>& out)
{
    GameLicence_Wipe(out);
    return Matches(kind, file, content_id, out) ? LicenceFind::Found : LicenceFind::OtherGame;
}

std::string GameLicence_Question(const GameLicenceKind& kind, const std::string& game)
{
    return std::string("This ") + kind.console + " game" + (game.empty() ? "" : " (" + game + ")") + " needs its " + kind.file +
           ". Choose it; it is used once, to install the game, and isn't kept.";
}
