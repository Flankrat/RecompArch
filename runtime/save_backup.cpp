// SPDX-License-Identifier: GPL-3.0-or-later
// Save backups (save_backup.h).
#include "save_backup.h"
#include "log.h"
#include "ios/ios.h"
#include "tas/tas.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <format>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
constexpr size_t kKeep = 5;   // backups kept per save folder (the oldest go)
std::mutex s_lock;
std::set<std::string> s_done;   // folders already backed up (or found empty) this session

// The folder's name under save_backups/: its path below the NAND root with each separator
// made a "_" ("memcard_USA_Card A", "title_00010000_52534245_data")
std::string Label(const fs::path& dir)
{
    std::error_code ec;
    fs::path rel = fs::relative(dir, fs::path(IOS_NandRoot()), ec);
    std::string s = (ec || rel.empty() ? dir.filename() : rel).generic_string();
    std::replace(s.begin(), s.end(), '/', '_');
    return s;
}

// Local date and time for the backup's folder name (sorts by age)
std::string Stamp()
{
    std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d_%H-%M-%S", &tm);
    return buf;
}
}   // namespace

fs::path SaveBackup_Root() { return fs::path(IOS_NandRoot()).parent_path() / "save_backups"; }

void SaveBackup_Before(const fs::path& dir)
{
    std::lock_guard lk(s_lock);
    const std::string key = dir.generic_string();
    if (!s_done.insert(key).second) return;   // (once per folder per session)
    // (not in TAS runs, unless a test asks: RECOMP_TEST_SAVE_BACKUP=1)
    const char* test = getenv("RECOMP_TEST_SAVE_BACKUP");
    if (Tas_Active() && !(test && *test == '1')) return;
    std::error_code ec;
    if (!fs::is_directory(dir, ec) || fs::is_empty(dir, ec)) return;   // nothing saved yet
    const fs::path base = SaveBackup_Root() / Label(dir);
    fs::path to = base / Stamp();
    // (two sessions in the same second: a suffix)
    for (int n = 2; fs::exists(to, ec); n++) to = base / std::format("{}_{}", Stamp(), n);
    fs::create_directories(to, ec);
    fs::copy(dir, to, fs::copy_options::recursive, ec);
    if (ec)
    {
        LOG_WARN("save backup: could not copy {} to {}: {}", dir.string(), to.string(), ec.message());
        return;
    }
    LOG_INFO("save backup: {} -> {}", fs::path(dir).make_preferred().string(), fs::path(to).make_preferred().string());
    // only the newest kKeep: the folder names are dates, so they sort oldest first
    std::vector<fs::path> all;
    for (const auto& e : fs::directory_iterator(base, ec))
        if (e.is_directory(ec)) all.push_back(e.path());
    std::sort(all.begin(), all.end());
    for (size_t i = 0; i + kKeep < all.size(); i++)
    {
        fs::remove_all(all[i], ec);
        LOG_INFO("save backup: removed the old backup {}", all[i].filename().string());
    }
}
