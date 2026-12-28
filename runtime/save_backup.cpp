// SPDX-License-Identifier: GPL-3.0-or-later
// Save backups (save_backup.h).
#include "save_backup.h"
#include "log.h"
#include "ios/ios.h"
#include "tas/tas.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace
{
constexpr size_t kKeep = 5;   // backups kept per save folder (the oldest go)
constexpr const char* kPartial = ".partial";   // a copy being made, or a backup being removed
constexpr int kMaxDepth = 32;   // (folders inside folders: a link that leads back up ends here)
constexpr uintmax_t kSpare = 16u << 20;   // left free on the disk, so the game can still save
std::mutex s_lock;
std::set<std::string> s_done;   // folders already backed up (or found empty) this session

// Paths as UTF-8 text: string() throws on some names on Windows
std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
std::string Text(fs::path p) { return Utf8(p.make_preferred()); }   // (for the log)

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

// Whether a folder's name is one Stamp made ("2026-12-22_18-30-05", also with "_2"). Folders the
// player put there under other names are never counted or removed.
bool IsStamp(const std::string& name)
{
    const char* shape = "dddd-dd-dd_dd-dd-dd";
    const size_t n = std::strlen(shape);
    if (name.size() < n) return false;
    for (size_t i = 0; i < n; i++)
        if (shape[i] == 'd' ? !std::isdigit((unsigned char)name[i]) : name[i] != shape[i]) return false;
    if (name.size() == n) return true;
    return name[n] == '_' && name.size() > n + 1 &&
           std::all_of(name.begin() + (ptrdiff_t)n + 1, name.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

// The finished backups in base, oldest first (the names are dates). One dated later than now (the clock
// was wrong, or summer time ended) counts as old, or it would stand as the newest until that day comes.
std::vector<fs::path> Backups(const fs::path& base)
{
    std::vector<fs::path> all;
    std::error_code ec;
    for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec))
        if (std::error_code e2; it->is_directory(e2) && IsStamp(Utf8(it->path().filename()))) all.push_back(it->path());
    std::sort(all.begin(), all.end());
    const fs::path last = base / (Stamp() + "_9999");
    std::stable_partition(all.begin(), all.end(), [&](const fs::path& p) { return p > last; });
    return all;
}

// What a backup holds, by its path inside the backup: every file (and the file it comes from) and folder
struct Tree
{
    std::map<fs::path, fs::path> files;
    std::set<fs::path> folders;
    uintmax_t bytes = 0;
};

// Whether a folder of an Xbox 360 saves folder holds downloaded packages or title updates
// (<profile>/<title>/<type> and <profile>/<title>/Headers/<type>, the console's content types)
bool X360Download(const fs::path& rel)
{
    std::vector<std::string> p;
    for (const fs::path& part : rel) p.push_back(Utf8(part));
    if (p.size() == 4 && p[2] == "Headers") p.erase(p.begin() + 2);
    return p.size() == 3 && p[0].size() == 16 && p[1].size() == 8 && (p[2] == "00000002" || p[2] == "000B0000");
}

// Adds `from`, a file or a folder with all that is in it, to the tree as `as`. False: something in it
// can't be read, so a copy of it wouldn't be complete.
bool Add(Tree& t, const fs::path& from, const fs::path& as, std::string& error, int depth = 0)
{
    std::error_code ec;
    const fs::file_status st = fs::status(from, ec);
    if (st.type() == fs::file_type::not_found) return true;
    if (ec || depth > kMaxDepth)
    {
        error = Text(from) + ": " + (ec ? ec.message() : std::string("too many folders inside each other"));
        return false;
    }
    if (fs::is_regular_file(st))
    {
        t.bytes += fs::file_size(from, ec);
        if (!ec) t.files[as] = from;
    }
    else if (fs::is_directory(st))
    {
        if (X360Download(as)) return true;
        if (!as.empty()) t.folders.insert(as);
        fs::directory_iterator it(from, ec);
        for (const fs::directory_iterator end; !ec && it != end; it.increment(ec))
            if (!Add(t, it->path(), as / it->path().filename(), error, depth + 1)) return false;
    }
    if (ec) error = Text(from) + ": " + ec.message();
    return !ec;
}

bool SameFile(const fs::path& a, const fs::path& b)
{
    std::error_code ea, eb;
    if (fs::file_size(a, ea) != fs::file_size(b, eb) || ea || eb) return false;
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    std::vector<char> ba(1 << 16), bb(1 << 16);
    while (fa && fb)
    {
        fa.read(ba.data(), (std::streamsize)ba.size());
        fb.read(bb.data(), (std::streamsize)bb.size());
        if (fa.gcount() != fb.gcount() || std::memcmp(ba.data(), bb.data(), (size_t)fa.gcount()) != 0) return false;
    }
    return fa.eof() && fb.eof();   // (not a read error)
}

// Whether the backup `to` holds exactly the tree's files
bool SameAs(const Tree& t, const fs::path& to)
{
    Tree there;
    std::string error;
    if (!Add(there, to, {}, error) || there.files.size() != t.files.size()) return false;
    for (const auto& [as, from] : t.files)
        if (auto it = there.files.find(as); it == there.files.end() || !SameFile(from, it->second)) return false;
    return true;
}

bool ReadParts(const std::vector<SavePart>& parts, Tree& t, std::string& error)
{
    for (const SavePart& p : parts)
    {
        if (!p.error.empty())
        {
            error = p.error;
            return false;
        }
        if (!Add(t, p.from, p.as, error)) return false;
    }
    return true;
}

// Notes in the list that `folder` couldn't be read (one that isn't there is no fault: it holds nothing)
void NoteFault(std::vector<SavePart>& parts, const fs::path& folder, const std::error_code& ec)
{
    if (ec && ec != std::errc::no_such_file_or_directory) parts.push_back({ folder, {}, Text(folder) + ": " + ec.message() });
}

// Removes a backup. Renamed first: were the program stopped halfway, what is left isn't taken for one
void Remove(const fs::path& backup)
{
    std::error_code ec;
    fs::path going = backup;
    going += kPartial;
    fs::rename(backup, going, ec);
    if (!ec) fs::remove_all(going, ec);
    if (ec) LOG_WARN("save backup: could not remove the old backup {}: {}", Text(backup), ec.message());
    else LOG_INFO("save backup: removed the old backup {}", Text(backup.filename()));
}

// Copies cut short in an earlier session, or ones that failed. Only old ones: another copy of the
// program may be making one right now.
void ClearPartials(const fs::path& base)
{
    std::error_code ec;
    std::vector<fs::path> old;
    for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string name = Utf8(it->path().filename());
        const size_t cut = name.size() - std::min(name.size(), std::strlen(kPartial));
        std::error_code e2;
        if (name.substr(cut) == kPartial && IsStamp(name.substr(0, cut)) && it->is_directory(e2) &&
            fs::last_write_time(it->path(), e2) < fs::file_time_type::clock::now() - std::chrono::hours(1) && !e2)
            old.push_back(it->path());
    }
    for (const fs::path& p : old) fs::remove_all(p, ec);
}

// One try at copying the tree to base/<date_time>. What it made of it is removed when that fails.
bool Copy(const std::vector<SavePart>& parts, const fs::path& base, fs::path& made, std::string& error)
{
    Tree t;
    if (!ReadParts(parts, t, error)) return false;
    std::error_code ec;
    fs::create_directories(base, ec);
    if (ec)
    {
        error = Text(base) + ": " + ec.message();
        return false;
    }
    if (const fs::space_info room = fs::space(base, ec); !ec && room.available < t.bytes + kSpare)
    {
        error = std::format("not enough room on the disk ({} KB needed)", (t.bytes + kSpare) / 1024);
        return false;
    }
    // (two in the same second: a number. create_directory says false for one that is there, so two
    // copies of the program never write into one folder)
    const std::string stamp = Stamp();
    fs::path to, partial;
    for (int n = 1;; n++)
    {
        to = base / (n == 1 ? stamp : std::format("{}_{}", stamp, n));
        partial = to;
        partial += kPartial;
        if (std::error_code e2; fs::exists(to, e2)) continue;
        if (fs::create_directory(partial, ec)) break;
        if (ec || n > 1000)
        {
            error = Text(partial) + ": " + (ec ? ec.message() : std::string("already there"));
            return false;
        }
    }
    for (const fs::path& f : t.folders)
        if (!ec) fs::create_directories(partial / f, ec);
    for (const auto& [as, from] : t.files)
    {
        if (ec) break;
        fs::create_directories((partial / as).parent_path(), ec);
        if (!ec) fs::copy_file(from, partial / as, ec);
        if (ec) error = Text(from) + ": " + ec.message();
    }
    if (ec && error.empty()) error = ec.message();
    // read back, and the saves read again: a copy that isn't theirs (something wrote to them meanwhile)
    // is no backup
    Tree now;
    if (!ec && (!ReadParts(parts, now, error) || !SameAs(now, partial)) && error.empty())
        error = "the saves changed while they were being copied";
    if (error.empty())
    {
        fs::rename(partial, to, ec);
        if (ec) error = Text(to) + ": " + ec.message();
    }
    if (!error.empty())
    {
        fs::remove_all(partial, ec);
        return false;
    }
    made = to;
    return true;
}

bool BackUp(const std::vector<SavePart>& parts, const fs::path& base, const std::string& what)
{
    ClearPartials(base);
    fs::path made;
    std::string error, first;
    if (!Copy(parts, base, made, first) && !Copy(parts, base, made, error))   // (once more: a passing fault)
    {
        LOG_WARN("save backup: could not copy {} to {}: {}", what, Text(base), error);
        return false;
    }
    LOG_INFO("save backup: {} -> {}", what, Text(made));
    // only the newest kKeep, and never the one just made
    std::vector<fs::path> all = Backups(base);
    std::erase(all, made);
    for (size_t i = 0; i + (kKeep - 1) < all.size(); i++) Remove(all[i]);
    return true;
}

// (not in TAS runs, unless a test asks: RECOMP_TEST_SAVE_BACKUP=1)
bool Skipped()
{
    const char* test = getenv("RECOMP_TEST_SAVE_BACKUP");
    return Tas_Active() && !(test && *test == '1');
}
}   // namespace

fs::path SaveBackup_Root() { return fs::path(IOS_NandRoot()).parent_path() / "save_backups"; }

void SaveBackup_Before(const fs::path& dir)
{
    std::lock_guard lk(s_lock);
    const std::string key = Utf8(dir);
    if (!s_done.insert(key).second) return;   // (once per folder per session)
    if (Skipped()) return;
    std::error_code ec;
    if (!fs::is_directory(dir, ec) || fs::is_empty(dir, ec)) return;   // nothing saved yet
    BackUp({ { dir, {} } }, SaveBackup_Root() / Label(dir), Text(dir));
}

std::vector<SavePart> SaveBackup_XboxParts(const fs::path& saves, const fs::path& install)
{
    std::vector<SavePart> parts;
    std::error_code ec;
    for (fs::directory_iterator it(saves, ec), end; !ec && it != end; it.increment(ec))
    {
        const fs::path name = it->path().filename();
        const std::string n = Utf8(name);
        if (n == "Cache" || n == "TitleCache" || (n.starts_with("Partition") && n.ends_with(".img"))) continue;
        parts.push_back({ it->path(), name });
    }
    NoteFault(parts, saves, ec);
    for (const char* n : { "UDATA", "TDATA" })
    {
        if (install.empty()) break;
        std::error_code e2;
        const bool there = fs::exists(saves / n, e2);
        NoteFault(parts, saves / n, e2);   // (not known: the installed game's old one must not stand in for it)
        if (there || e2) continue;
        if (fs::is_directory(install / n, e2)) parts.push_back({ install / n, n });
        else NoteFault(parts, install / n, e2);
    }
    return parts;
}

std::vector<SavePart> SaveBackup_X360Parts(const fs::path& saves, const fs::path& old)
{
    std::error_code ec;
    // (saves that can't be looked at are not empty ones: reading them then says why, and the older place isn't
    // taken for them)
    if (old.empty() || (fs::exists(saves, ec) && !fs::is_empty(saves, ec)) || ec) return { { saves, {} } };
    std::vector<SavePart> parts;
    for (fs::directory_iterator it(old, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename() != "cache") parts.push_back({ it->path(), it->path().filename() });
    NoteFault(parts, old, ec);
    return parts;
}

bool SaveBackup_Read(const std::vector<SavePart>& parts, std::map<fs::path, fs::path>& files, std::set<fs::path>& folders,
                     uintmax_t& bytes, std::string& error)
{
    Tree t;
    const bool ok = ReadParts(parts, t, error);
    files = std::move(t.files), folders = std::move(t.folders), bytes = t.bytes;
    return ok;
}

bool SaveBackup_BeforeSession(const std::vector<SavePart>& parts, const fs::path& base)
{
    std::lock_guard lk(s_lock);
    if (Skipped() || parts.empty()) return true;
    const std::string what = Text(parts[0].as.empty() ? parts[0].from : parts[0].from.parent_path());
    Tree t;
    std::string error;
    if (!ReadParts(parts, t, error))
    {
        LOG_WARN("save backup: could not read {}: {}", what, error);
        return false;
    }
    if (t.files.empty()) return true;   // nothing saved yet
    const std::vector<fs::path> all = Backups(base);
    if (!all.empty() && SameAs(t, all.back()))
    {
        LOG_INFO("save backup: {} is as in the newest backup, {}", what, Text(all.back()));
        return true;
    }
    return BackUp(parts, base, what);
}
