// SPDX-License-Identifier: GPL-3.0-or-later
// Bringing an older RecompArch folder's data over (old_folder.h). Paths inside a RecompArch folder
// are stored relative to it (config.cpp WritePath), so a copy needs no rewriting; folders of disc
// images outside it are picked again in "Game folders...".
#include "old_folder.h"
#include "../log.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
// What in a data folder is the player's. Everything else in a portable folder is the program's
// (its files come with the new install) or is made again (shader cache, compiled objects, dumps).
constexpr const char* kItems[] = {
    "config.ini", "games", "game", "controllers", "profiles", "covers", "library_art", "library.txt",
    "gba", "nand", "saves", "saves_waiting", "shaders", "textures", "mods", "gecko", "screenshots",
    "skylanders", "infinity", "keys", "postprocess.ini", "retroachievements.ini",
};

// Settings files at the top of the folder. The program writes config.ini on its first start, so the
// new folder already has one: the old folder's takes its place, and the new one is kept beside it
// as <name>.before-import. Everything else that is already there stays.
constexpr const char* kSettings[] = { "config.ini", "library.txt", "postprocess.ini", "retroachievements.ini" };

struct File
{
    fs::path rel;
    uint64_t size;
};

bool IsSettings(const fs::path& rel)
{
    for (const char* name : kSettings)
        if (rel == name) return true;
    return false;
}

// (only used on the settings files, which are small)
bool SameContent(const fs::path& a, const fs::path& b)
{
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb) return false;
    return std::equal(std::istreambuf_iterator<char>(fa), std::istreambuf_iterator<char>(),
                      std::istreambuf_iterator<char>(fb), std::istreambuf_iterator<char>());
}

// The files of one item; a game folder's build/ (compiled objects) is left out: it is made again
void Collect(const fs::path& from, const fs::path& item, std::vector<File>& out)
{
    std::error_code ec;
    const fs::path at = from / item;
    if (fs::is_regular_file(at, ec))
    {
        out.push_back({ item, fs::file_size(at, ec) });
        return;
    }
    if (!fs::is_directory(at, ec)) return;
    for (auto it = fs::recursive_directory_iterator(at, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        std::error_code e2;
        if (it->is_directory(e2))
        {
            // games/<game>/build
            if (item == "games" && it.depth() == 1 && it->path().filename() == "build") it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(e2))
            out.push_back({ item / it->path().lexically_relative(at), it->file_size(e2) });
    }
}
}

bool OldFolder_Looks(const fs::path& from)
{
    std::error_code ec;
    return fs::is_regular_file(from / "config.ini", ec) || fs::is_directory(from / "games", ec) ||
           fs::is_regular_file(from / "library.txt", ec);
}

OldFolderResult OldFolder_Import(const fs::path& from, const fs::path& to, OldFolderProgress& progress)
{
    OldFolderResult r;
    std::error_code ec;
    if (fs::equivalent(from, to, ec))
    {
        r.error = "That is the folder this program already uses.";
        return r;
    }
    if (!OldFolder_Looks(from))
    {
        r.error = "That folder holds no RecompArch data (no config.ini, games folder or game folder list). "
                  "Pick the RecompArch folder itself.";
        return r;
    }
    std::vector<File> files;
    for (const char* item : kItems) Collect(from, item, files);
    // the functions found while playing, one list per game
    for (auto it = fs::directory_iterator(from, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
    {
        const std::string name = it->path().filename().string();
        std::error_code e2;
        if (name.starts_with("recomp_discovered_") && it->is_regular_file(e2))
            files.push_back({ it->path().filename(), it->file_size(e2) });
    }
    uint64_t total = 0;
    for (const File& f : files) total += f.size;
    progress.total = total;
    const fs::space_info space = fs::space(to, ec);
    if (!ec && space.available < total)
    {
        r.error = "Not enough free space: " + std::to_string(total >> 20) + " MB are needed.";
        return r;
    }
    for (const File& f : files)
    {
        if (progress.cancel)
        {
            r.error = "Stopped. What was copied stays; bringing the folder in again copies the rest.";
            break;
        }
        const fs::path dst = to / f.rel;
        bool take = !fs::exists(dst, ec);
        if (!take && IsSettings(f.rel) && !SameContent(from / f.rel, dst))
        {
            // (a second import leaves the first one's .before-import alone, and this file with it)
            fs::path saved = dst;
            saved += ".before-import";
            take = !fs::exists(saved, ec) && fs::copy_file(dst, saved, ec);
        }
        if (!take) r.kept++;
        else
        {
            fs::create_directories(dst.parent_path(), ec);
            // (under another name first, so a stopped or failed copy is never taken for the file)
            fs::path part = dst;
            part += ".part";
            fs::copy_file(from / f.rel, part, fs::copy_options::overwrite_existing, ec);
            if (!ec) fs::rename(part, dst, ec);
            if (ec)
            {
                LOG_WARN("old folder: {} not copied: {}", f.rel.generic_string(), ec.message());
                fs::remove(part, ec);
                r.failed++;
            }
            else r.copied++;
        }
        progress.done += f.size;
    }
    if (r.failed && r.error.empty()) r.error = std::to_string(r.failed) + " files couldn't be copied (see the log).";
    LOG_INFO("old folder: {} -> {}: {} copied, {} already there, {} failed", from.string(), to.string(), r.copied,
             r.kept, r.failed);
    return r;
}
