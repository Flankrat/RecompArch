// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_unfinished.h"

#include <atomic>
#include <map>
#include <system_error>

#include "../log.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace cafe::unfinished
{
namespace
{
std::vector<fs::path> s_folders;
std::map<fs::path, fs::path> s_files;                 // the file -> the copy (empty: it is new)
std::atomic<Clock::duration::rep> s_lastChange{ 0 };

fs::path CopiesOf(const fs::path& folder) { return folder.parent_path() / "unfinished" / folder.filename(); }

// Where the copy of a file belongs: the same path within its folder's copies, so that it can be put back
// without a list. Empty: the file is in none of the folders.
fs::path CopyOf(const fs::path& file)
{
    for (const fs::path& folder : s_folders)
    {
        const fs::path inside = file.lexically_relative(folder);
        if (!inside.empty() && *inside.begin() != ".." && *inside.begin() != ".") return CopiesOf(folder) / inside;
    }
    return {};
}
bool PutBack(const fs::path& copy, const fs::path& file)
{
    std::error_code e;
    fs::create_directories(file.parent_path(), e);
    fs::rename(copy, file, e);        // (takes the place of what is there)
    if (e) LOG_ERROR("A save that was not finished could not be put back: {}", e.message());
    return !e;
}
void RemoveFolders()
{
    std::error_code e;
    for (const fs::path& folder : s_folders)
    {
        // (only empty ones: a copy that could not be put back stays)
        std::vector<fs::path> inside;
        for (const auto& entry : fs::recursive_directory_iterator(CopiesOf(folder), e))
            if (entry.is_directory(e)) inside.push_back(entry.path());
        for (auto k = inside.rbegin(); k != inside.rend(); ++k) fs::remove(*k, e);
        fs::remove(CopiesOf(folder), e);
        fs::remove(CopiesOf(folder).parent_path(), e);
    }
}
}

void Begin(const std::vector<fs::path>& folders)
{
    s_folders.clear();
    for (const fs::path& folder : folders)
        if (!folder.empty()) s_folders.push_back(folder.has_filename() ? folder : folder.parent_path());
    s_files.clear();
    s_lastChange = 0;
    std::error_code e;
    for (const fs::path& folder : s_folders)
    {
        std::vector<fs::path> copies;
        for (const auto& entry : fs::recursive_directory_iterator(CopiesOf(folder), e))
            if (entry.is_regular_file(e)) copies.push_back(entry.path());
        for (const fs::path& copy : copies)
            if (PutBack(copy, folder / copy.lexically_relative(CopiesOf(folder))))
                LOG_WARN("The game was ended while it was saving: the save before that is back");
        fs::remove(CopiesOf(folder).parent_path() / "part", e);
    }
    RemoveFolders();
}

void Changes(const fs::path& file)
{
    if (s_files.contains(file)) return;
    std::error_code e;
    if (!fs::exists(file, e)) { s_files.emplace(file, fs::path()); return; }
    const fs::path copy = CopyOf(file);
    if (copy.empty()) return;
    // (in two steps, so that a copy that is there is always a whole one)
    const fs::path part = CopiesOf(s_folders.front()).parent_path() / "part";
    fs::create_directories(part.parent_path(), e);
    fs::create_directories(copy.parent_path(), e);
    fs::copy_file(file, part, fs::copy_options::overwrite_existing, e);
    if (!e) fs::rename(part, copy, e);
    if (e)
    {
        LOG_WARN("There is no copy of the save the game is about to change: {}", e.message());
        fs::remove(part, e);
        return;
    }
    s_files[file] = copy;
}

void Done(const fs::path& file)
{
    const auto it = s_files.find(file);
    if (it == s_files.end()) return;
    std::error_code e;
    if (!it->second.empty()) fs::remove(it->second, e);
    s_files.erase(it);
}

void Undo(const fs::path& file)
{
    const auto it = s_files.find(file);
    if (it == s_files.end()) return;
    if (!it->second.empty()) PutBack(it->second, file);
    s_files.erase(it);
}

bool End(bool cutOff)
{
    std::error_code e;
    for (const auto& [file, copy] : s_files)
    {
        if (!cutOff) { if (!copy.empty()) fs::remove(copy, e); }
        else if (copy.empty()) fs::remove(file, e);
        else PutBack(copy, file);
    }
    const bool any = cutOff && !s_files.empty();
    s_files.clear();
    RemoveFolders();
    return any;
}

void Changed() { s_lastChange = Clock::now().time_since_epoch().count(); }
Clock::time_point LastChange() { return Clock::time_point(Clock::duration(s_lastChange.load())); }
}
