// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_unfinished.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <map>

#include "../log.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace cafe::unfinished
{
namespace
{
constexpr std::chrono::milliseconds kQuiet{ 10000 };

std::vector<fs::path> s_folders;
// The file -> the copy (empty: it is new). One with a copy that isn't there itself was removed.
std::map<fs::path, fs::path> s_files;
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
bool IsThere(const fs::path& file) { std::error_code e; return fs::exists(file, e); }
// In two steps, so that a copy that is there is always a whole one
std::error_code MakeCopy(const fs::path& file, const fs::path& copy)
{
    const fs::path part = CopiesOf(s_folders.front()).parent_path() / "part";
    std::error_code e, ignored;
    fs::create_directories(copy.parent_path(), e);
    if (!e && fs::file_size(file, ignored) > LargestFile() && !ignored) e = std::make_error_code(std::errc::no_space_on_device);
    if (!e) fs::copy_file(file, part, fs::copy_options::overwrite_existing, e);
    if (!e) fs::rename(part, copy, e);
    if (e)
    {
        LOG_WARN("A save could not be copied, so the game may not change it: {}", e.message());
        fs::remove(part, ignored);
    }
    return e;
}
bool PutBack(const fs::path& copy, const fs::path& file)
{
    std::error_code e;
    fs::create_directories(file.parent_path(), e);
    fs::rename(copy, file, e);        // (takes the place of what is there)
    if (e == std::errc::cross_device_link)        // (the folder of saves leads to another disk)
    {
        fs::copy_file(copy, file, fs::copy_options::overwrite_existing, e);
        std::error_code ignored;
        if (!e) fs::remove(copy, ignored);
    }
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

std::error_code Changes(const fs::path& file)
{
    if (s_files.contains(file)) return {};
    std::error_code e;
    if (!fs::exists(file, e))
    {
        if (!e) s_files.emplace(file, fs::path());       // (an error: nobody knows whether there is one)
        return e;
    }
    const fs::path copy = CopyOf(file);
    if (copy.empty()) return {};
    e = MakeCopy(file, copy);
    if (!e) s_files[file] = copy;
    return e;
}

std::error_code Remove(const fs::path& file)
{
    std::error_code e;
    const auto it = s_files.find(file);
    const fs::path copy = CopyOf(file);
    if (it != s_files.end() || copy.empty() || fs::is_directory(file, e))
    {
        fs::remove(file, e);
        if (!e && it != s_files.end() && it->second.empty()) s_files.erase(it);     // (new, and gone again)
        return e;
    }
    fs::create_directories(copy.parent_path(), e);
    if (!e) fs::rename(file, copy, e);
    if (e == std::errc::cross_device_link)
    {
        e = MakeCopy(file, copy);
        if (!e) fs::remove(file, e);
        std::error_code ignored;
        if (e) fs::remove(copy, ignored);
    }
    if (!e) s_files[file] = copy;
    return e;
}

void Settle()
{
    std::chrono::milliseconds quiet = kQuiet;
#ifdef CAFE_CHECKS
    if (const char* given = std::getenv("RECOMP_TEST_QUIET")) quiet = std::chrono::milliseconds(std::atoi(given));
#endif
    if (s_files.empty() || Clock::now() - LastChange() < quiet) return;
    // (a file is still being written: the game isn't done saving, however long it takes)
    if (std::any_of(s_files.begin(), s_files.end(), [](const auto& f) { return IsThere(f.first); })) return;
    std::error_code e;
    for (const auto& [file, copy] : s_files)
        if (!copy.empty()) fs::remove(copy, e);
    s_files.clear();
}

void Done(const fs::path& file)
{
    const auto it = s_files.find(file);
    if (it == s_files.end()) return;
    if (!it->second.empty() && !IsThere(file)) return;       // (removed; the new one could not even be begun)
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

Ended End(bool cutOff)
{
    if (cutOff) Settle();
    std::error_code e;
    Ended how = Ended::Whole;
    for (const auto& [file, copy] : s_files)
    {
        if (!cutOff) { if (!copy.empty()) fs::remove(copy, e); }
        else if (copy.empty()) { fs::remove(file, e); how = std::max(how, Ended::NewOnesGone); }
        else how = std::max(how, PutBack(copy, file) ? Ended::OldOnesBack : Ended::OldOnesMissing);
    }
    s_files.clear();
    RemoveFolders();
    return how;
}

uint64_t LargestFile()
{
#ifdef CAFE_CHECKS
    if (const char* full = std::getenv("RECOMP_TEST_DISK_FULL")) return std::strtoull(full, nullptr, 0);
#endif
    return UINT64_MAX;
}

void Changed() { s_lastChange = Clock::now().time_since_epoch().count(); }
Clock::time_point LastChange() { return Clock::time_point(Clock::duration(s_lastChange.load())); }
}
