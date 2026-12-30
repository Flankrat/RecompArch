// SPDX-License-Identifier: GPL-3.0-or-later
// Puts an update's files in place, or finishes one that was cut off (apply.h).
#include "apply.h"
#include "../sha256.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using nlohmann::json;

namespace update
{
namespace
{
constexpr const char* kUnread = "?";
constexpr const char* kBeside = ".recomparch-new";   // a copy that waits beside its place

fs::path Of(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string U8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
fs::path Ours(const fs::path& root) { return root / kOurFolder; }
fs::path JournalFile(const fs::path& root) { return Ours(root) / "journal.json"; }

void Changed()
{
    if (g_applyChanged) g_applyChanged();
}
fs::file_type TypeOf(const fs::path& p)
{
    std::error_code ec;
    const fs::file_type t = fs::status(p, ec).type();
    // (a link that leads nowhere is something that is in the way, not nothing)
    if (t == fs::file_type::not_found) return fs::symlink_status(p, ec).type();
    return t;
}
bool Nothing(const fs::path& p)
{
    const fs::file_type t = TypeOf(p);
    return t == fs::file_type::not_found || t == fs::file_type::none;
}
std::string ReadText(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
std::string TextHash(const std::string& s)
{
    Sha256 h;
    h.Add((const uint8_t*)s.data(), s.size());
    return h.Hex();
}

// Content is on the disk itself, not only on its way there; for a folder: the names in it. (Windows
// keeps the names itself: Rename below waits for that)
bool Flush(const fs::path& p)
{
    if (!g_applyFlushes) return true;
#ifdef _WIN32
    if (TypeOf(p) == fs::file_type::directory) return true;
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = FlushFileBuffers(h) || GetLastError() == ERROR_INVALID_FUNCTION || GetLastError() == ERROR_NOT_SUPPORTED;
    CloseHandle(h);
#else
    const int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    // (a file system that can't has nothing more to give)
    const bool ok = fsync(fd) == 0 || errno == EINVAL || errno == ENOTSUP;
    close(fd);
#endif
    return ok;
}

// The names of the files in place are on the disk too: only then may the copies go
void FlushFolders(const fs::path& root, const Journal& j)
{
    std::set<fs::path> folders{ root };
    for (const Journal::Entry& e : j.files) folders.insert((root / Of(e.path)).parent_path());
    for (const auto& [path, hash] : j.removed) folders.insert((root / Of(path)).parent_path());
    for (const fs::path& f : folders) Flush(f);
}

bool Rename(const fs::path& from, const fs::path& to)
{
#ifdef _WIN32
    const bool ok = MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    const bool ok = ::rename(from.c_str(), to.c_str()) == 0;
#endif
    if (ok) Changed();
    return ok;
}

bool MayRun(const fs::path& p)
{
    std::error_code ec;
    return (fs::status(p, ec).permissions() & fs::perms::owner_exec) != fs::perms::none;
}

// A real copy (a second name of the same file would be damaged together with it), on the disk
bool Copy(const fs::path& from, const fs::path& to, bool exec)
{
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (g_applyMayWrite && !g_applyMayWrite()) return false;
    fs::remove(to, ec);
    if (!fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec) || ec) return false;
    fs::permissions(to, fs::perms::owner_write, fs::perm_options::add, ec);   // (a read-only one couldn't be flushed or replaced)
#ifndef _WIN32
    fs::permissions(to, exec ? fs::perms(0755) : fs::perms(0644), ec);
#else
    (void)exec;
#endif
    const bool ok = Flush(to);
    Changed();
    return ok;
}

// Moves what lies at a place into aside/, whatever it is
bool MoveAside(const fs::path& root, const fs::path& place, fs::path& aside)
{
    std::error_code ec;
    fs::create_directories(Ours(root) / "aside", ec);
    for (int i = 0;; i++)
    {
        aside = Ours(root) / "aside" / Of(std::to_string(i) + "-" + U8(place.filename()));
        if (Nothing(aside)) break;
    }
    return Rename(place, aside);
}

// The file `from` takes its place, tried for 5 s (a virus scanner may hold a new file for a moment).
// Windows replaces no file that is in use or read-only, no system replaces a folder; but all of these can
// be moved away, and then the new one goes in at once.
bool PutIn(const fs::path& root, const fs::path& from, const fs::path& place)
{
    for (int i = 0; i < g_applyTries; i++)
    {
        if (Rename(from, place)) return true;
        fs::path aside;
        if (!Nothing(place) && MoveAside(root, place, aside))
        {
            if (Rename(from, place)) return true;
            Rename(aside, place);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

bool TakeAway(const fs::path& root, const fs::path& place)
{
    std::error_code ec;
    if (fs::remove(place, ec))
    {
        Changed();
        return true;
    }
    fs::path aside;
    return Nothing(place) || MoveAside(root, place, aside);
}

// A file in place is right: its content, and on Linux its right to run
bool Right(const std::string& hash, const std::string& want, const fs::path& place, bool exec)
{
#ifdef _WIN32
    (void)place;
    (void)exec;
    return hash == want;
#else
    return hash == want && (want.empty() || !exec || MayRun(place));
#endif
}

fs::path Beside(const fs::path& place)
{
    fs::path p = place;
    p += kBeside;
    return p;
}

// The old file is kept in backup/, or beside its place: going back without room for a copy (PutRight) was cut off there
bool HasOld(const fs::path& root, const std::string& path, const std::string& hash)
{
    return HashOf(Ours(root) / "backup" / Of(path)) == hash || HashOf(Beside(root / Of(path))) == hash;
}

// One entry as the new release (or, going back, the old one) has it
bool PutRight(const fs::path& root, const Journal::Entry& e, bool forwards, std::string& why)
{
    const std::string& want = forwards ? e.after : e.before;
    const fs::path place = root / Of(e.path), good = Ours(root) / (forwards ? "new" : "backup") / Of(e.path);
    why = (want.empty() ? "cannot remove " : "cannot write ") + e.path;
    if (want.empty()) return TakeAway(root, place);
    const fs::path beside = Beside(place);
    if (!forwards && HashOf(good) != want && HashOf(beside) == want) return PutIn(root, beside, place);   // (the backup itself, see below)
    if (!Copy(good, beside, forwards ? e.exec : e.execBefore))
    {
        std::error_code ec;
        fs::remove(beside, ec);
        // (no room for a copy: going back must work all the same, so the backup itself goes in)
        if (forwards || !Rename(good, beside)) return false;
    }
    return PutIn(root, beside, place);
}

bool SameButForCapitals(const std::string& a, const std::string& b)
{
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; };
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return lower(x) == lower(y); });
}

// What the program needs to start comes with the program (on Windows it needs no file beside it, on Linux it starts
// with the libraries of the release before): so it goes first, and from the first change on the program that is
// there knows how to finish. Then the libraries. The list of files goes last.
int Rank(const std::string& path, const std::string& start)
{
    if (path == kListFile) return 3;
    if (path == start) return 0;
    const bool library = path.find('/') == std::string::npos && (path.find(".dll") != std::string::npos || path.find(".so") != std::string::npos);
    return library ? 1 : 2;
}

// Reads the plan the hub wrote, copies the new files and the old ones, and writes the journal. False:
// nothing in the program's folder was changed.
bool Prepare(const fs::path& root, const fs::path& self, Journal& j, std::string& why)
{
    // (the copies are made in update/, which every hub removes, also v0.1.66's: cut off early, nothing of them stays)
    const fs::path files = root / "update" / "files", ours = Ours(root), copies = root / "update" / "copies";
    auto no = [&](const std::string& s) {
        why = s;
        return false;
    };
    std::vector<std::pair<std::string, std::string>> steps;
    bool header = false;
    std::ifstream plan(root / "update" / "plan.txt", std::ios::binary);
    for (std::string line; std::getline(plan, line);)
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "recomparch-update 1") header = true;
        const size_t tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const std::string key = line.substr(0, tab), value = line.substr(tab + 1);
        if (key == "version") j.version = value;
        // (paths stay inside the folder: the hub wrote them, checked; checked again here)
        else if (value != SafeRelative(value)) return no("the update's plan is damaged");
        else if (key == "start" && value.find('/') == std::string::npos) j.start = value;
        else if (key == "put" || key == "append" || key == "remove") steps.push_back({ key, value });
    }
    if (!header || j.start.empty() || steps.empty() || steps.back().second != kListFile) return no("the update's plan is missing or damaged");
    std::map<std::string, ListedFile> list, own;
    const std::string listText = ReadText(files / kListFile);
    if (!ParseList(listText, list)) return no("the new release's list of files is missing or damaged");
    ParseList(ReadText(root / kListFile), own);
    list[kListFile] = { listText.size(), TextHash(listText), false };

    std::error_code ec;
    fs::remove_all(copies, ec);
    for (const char* folder : { "new", "backup" }) fs::create_directories(copies / folder, ec);
    for (const auto& [key, path] : steps)
    {
        const fs::path place = root / Of(path);
        if (key == "remove")
        {
            // only what is still the old release's, and not a file of the new one whose name has other capitals
            const bool renamed = std::any_of(list.begin(), list.end(), [&](const auto& f) { return SameButForCapitals(f.first, path); });
            const auto old = own.find(path);
            if (renamed || old == own.end() || HashOf(place) != old->second.sha256) continue;
            const fs::path backup = copies / "backup" / Of(path);
            if (!Copy(place, backup, MayRun(place)) || HashOf(backup) != old->second.sha256) return no("cannot write " + U8(backup) + " (is the disk full?)");
            j.removed.push_back({ path, old->second.sha256 });
            continue;
        }
        const auto want = list.find(path);
        if (want == list.end()) return no("the new release's list of files doesn't have " + path);
        Journal::Entry e{ path, "", want->second.sha256, want->second.exec, false };
        const fs::path copy = copies / "new" / Of(path);
        if (HashOf(files / Of(path)) != e.after) return no("the new " + path + " is missing or damaged");
        if (!Copy(files / Of(path), copy, e.exec) || HashOf(copy) != e.after) return no("cannot write " + U8(copy) + " (is the disk full?)");
#ifndef _WIN32
        e.exec = e.exec && MayRun(copy);   // (a drive that knows no such right)
#endif
        if (key == "append" && TypeOf(place) == fs::file_type::regular)
        {
            j.keyLists.push_back({ path, e.after });
            continue;
        }
        if (TypeOf(place) == fs::file_type::regular)   // (a folder that is in the way is moved aside later)
        {
            const fs::path backup = copies / "backup" / Of(path);
            for (int i = 0; (e.before = HashOf(place)) == kUnread; i++)
            {
                if (i >= g_applyTries) return no("cannot read " + path + ": is a program using it?");
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            e.execBefore = MayRun(place);
            if (!Copy(place, backup, e.execBefore) || HashOf(backup) != e.before) return no("cannot write " + U8(backup) + " (is the disk full?)");
        }
        j.files.push_back(e);
    }
    std::stable_sort(j.files.begin(), j.files.end(), [&](const auto& x, const auto& y) { return Rank(x.path, j.start) < Rank(y.path, j.start); });
    // the updater that will know how to go on is this one
    j.updater = HashOf(self);
    if (!Copy(self, copies / kUpdaterFile, true) || HashOf(copies / kUpdaterFile) != j.updater) return no("cannot write " + U8(copies / kUpdaterFile));
    Flush(copies);
    for (fs::recursive_directory_iterator it(copies, ec), end; !ec && it != end; it.increment(ec))
        if (std::error_code none; it->is_directory(none)) Flush(it->path());
    // (without a journal they are only rubbish in updating/, so a cut between these does nothing)
    for (const char* name : { "new", "backup", kUpdaterFile })
    {
        fs::remove_all(ours / name, ec);
        for (int i = 0; !Rename(copies / name, ours / name); i++)
        {
            if (i >= g_applyTries) return no("cannot write " + U8(ours / name));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    Flush(ours);
    return WriteJournal(root, j) || no("cannot write " + U8(JournalFile(root)));
}

void WriteFinished(const fs::path& root, Journal& j, const LogFn& log)
{
    FlushFolders(root, j);
    j.finished = true;
    if (!WriteJournal(root, j)) log("cannot write the journal");
}

// What comes after the files. Nothing that fails here undoes the update
void Finish(const fs::path& root, Journal& j, const LogFn& log)
{
    std::error_code ec;
    for (const auto& [path, hash] : j.keyLists)
    {
        const fs::path place = root / Of(path), piece = Ours(root) / "new" / Of(path), whole = Ours(root) / "whole";
        const std::string was = HashOf(place), have = ReadText(place), more = ReadText(piece);
        if (have.ends_with(more)) continue;
        // (what the player added is never lost: a list that can't be read stays as it is)
        bool ok = was == (was.empty() ? "" : TextHash(have)) && TextHash(more) == hash && (!g_applyMayWrite || g_applyMayWrite());
        if (ok)
        {
            std::ofstream f(whole, std::ios::binary | std::ios::trunc);
            f << have << more;
            f.close();
            ok = (bool)f;
            Changed();
        }
        if (!ok || !Flush(whole) || !PutIn(root, whole, place)) log("cannot add to " + path);
    }
    for (const auto& [path, hash] : j.removed)
        if (HashOf(root / Of(path)) == hash && !TakeAway(root, root / Of(path))) log("cannot remove " + path);
    WriteFinished(root, j, log);
}
// ... and after going back: what was removed already is there again. (What a list of shader keys got stays in it)
void FinishBack(const fs::path& root, Journal& j, const LogFn& log)
{
    for (const auto& [path, hash] : j.removed)
    {
        std::string why;
        if (Nothing(root / Of(path)) && HasOld(root, path, hash) && !PutRight(root, { path, hash, "", false, MayRun(Ours(root) / "backup" / Of(path)) }, false, why))
            log(why);
    }
    WriteFinished(root, j, log);
}

// Somebody unpacked another release here: a whole one, and the list that lies there is neither the old nor the new
// one. (A folder in the way of a new file is no sign of that)
bool AnotherRelease(const fs::path& root, const Journal& j)
{
    const std::string list = HashOf(root / kListFile);
    for (const Journal::Entry& e : j.files)
        if (e.path == kListFile && (list == e.before || list == e.after)) return false;
    return WholeRelease(root);
}

// Looks at every file, puts right what isn't, looks again
Report Resolve(const fs::path& root, Journal& j, const LogFn& log)
{
    Report o{ Result::Stuck, j.version, j.start, "" };
    for (int round = 0; round < 6; round++)
    {
        const View v = LookAt(root, j);
        if (v.unknown && AnotherRelease(root, j))
        {
            log("the folder is another whole release: it stays as it is");
            o.result = Result::Dropped;
            return o;
        }
        if (v.allNew)
        {
            if (!j.finished) Finish(root, j, log);
            o.result = Result::Installed;
            return o;
        }
        if (!j.forwards && v.allOld)
        {
            if (!j.finished) FinishBack(root, j, log);
            o.result = Result::PutBack;
            o.why = j.why;
            return o;
        }
        if (!v.canNew) o.why = v.lost + " has vanished: a virus scanner may have removed it";
        if (!v.canNew && !v.canOld) return o;
        if (j.forwards && v.canOld && (!v.canNew || round >= 2))
        {
            for (size_t i = 0; o.why.empty() && i < j.files.size(); i++)
                if (v.now[i] != j.files[i].after) o.why = j.files[i].path + " doesn't stay in its place: a virus scanner may have removed it";
            // written down before the first file goes back: from now on it is only back
            log("turning back: " + o.why);
            j.forwards = j.finished = false;
            j.why = o.why;
            if (!WriteJournal(root, j)) return o;
        }
        if (j.finished)   // (the files were changed since: what comes after them is done again)
        {
            j.finished = false;
            if (!WriteJournal(root, j)) return o;
        }
        // (forwards after all when an old file is lost: a whole new release is better than a mix)
        const bool forwards = v.canNew && (j.forwards || !v.canOld);
        for (size_t n = 0; n < j.files.size(); n++)
        {
            const size_t i = forwards ? n : j.files.size() - 1 - n;
            const Journal::Entry& e = j.files[i];
            const fs::path place = root / Of(e.path);
            if (Right(v.now[i], forwards ? e.after : e.before, place, forwards ? e.exec : e.execBefore)) continue;
            // a file nobody knows is moved aside, not deleted
            fs::path aside;
            if (v.now[i] != e.before && v.now[i] != e.after && !Nothing(place)) MoveAside(root, place, aside);
            std::string why;
            if (PutRight(root, e, forwards, why))
            {
                log((forwards ? "new: " : "old again: ") + e.path);
                continue;
            }
            log(why);
            o.why = why;
            if (forwards && round < 1) round = 1;   // (it was tried for long enough)
            break;
        }
    }
    return o;
}
}   // namespace

std::string SafeRelative(const std::string& name)
{
    if (name.empty()) return {};
    std::string s = name;
    for (char& c : s)
        if (c == '\\') c = '/';
    if (s[0] == '/' || s.find(':') != std::string::npos) return {};
    for (unsigned char c : s)
        if (c < 32 || c == 127) return {};
    std::string out;
    size_t pos = 0;
    while (pos <= s.size())
    {
        size_t next = s.find('/', pos);
        std::string part = s.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
        if (part == "..") return {};
        if (!part.empty() && part != ".") out += (out.empty() ? "" : "/") + part;
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    return out;
}

bool ParseList(const std::string& text, std::map<std::string, ListedFile>& out)
{
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("files") || !j.at("files").is_array()) return false;
    for (const auto& f : j.at("files"))
    {
        if (!f.is_object()) return false;
        // (read by type: anything unexpected counts as missing)
        const auto path = f.find("path"), size = f.find("size"), sha = f.find("sha256"), exec = f.find("exec");
        const std::string name = path != f.end() && path->is_string() ? SafeRelative(path->get<std::string>()) : "";
        if (name.empty()) return false;
        out[name] = { size != f.end() && size->is_number_unsigned() ? size->get<uint64_t>() : 0,
                      sha != f.end() && sha->is_string() ? sha->get<std::string>() : "", exec != f.end() && exec->is_boolean() && exec->get<bool>() };
    }
    return !out.empty();
}

bool IsKeyList(const std::string& path) { return path.starts_with("shadercache/") && path.ends_with("_keys.bin"); }

std::string HashOf(const fs::path& file)
{
    const fs::file_type t = TypeOf(file);
    if (t == fs::file_type::not_found || t == fs::file_type::none) return {};
    std::ifstream f(file, std::ios::binary);
    if (t != fs::file_type::regular || !f) return kUnread;
    Sha256 s;
    std::vector<char> buf(1 << 20);
    while (f)
    {
        f.read(buf.data(), (std::streamsize)buf.size());
        s.Add((const uint8_t*)buf.data(), (size_t)f.gcount());
    }
    return f.bad() ? kUnread : s.Hex();
}

Lock::State Lock::Take(const fs::path& root, bool updater)
{
    if (m_handle != -1) return State::Ours;
    std::error_code ec;
    fs::create_directories(Ours(root), ec);
    const fs::path file = Ours(root) / "lock";
    const char who = updater ? 'u' : 'h';
#ifdef _WIN32
    // (others may read who has it, not write; the handle isn't inheritable)
    const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        if (GetLastError() != ERROR_SHARING_VIOLATION) return State::Impossible;
        char c = 'u';
        const HANDLE r = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        DWORD n = 0;
        if (r != INVALID_HANDLE_VALUE)
        {
            (void)ReadFile(r, &c, 1, &n, nullptr);
            CloseHandle(r);
        }
        return c == 'h' ? State::Hub : State::Updater;
    }
    DWORD n = 0;
    (void)WriteFile(h, &who, 1, &n, nullptr);
    m_handle = (intptr_t)h;
#else
    const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return State::Impossible;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0)
    {
        char c = 'u';
        const bool busy = errno == EWOULDBLOCK;
        if (pread(fd, &c, 1, 0) != 1) c = 'u';
        close(fd);
        return !busy ? State::Impossible : c == 'h' ? State::Hub : State::Updater;
    }
    if (pwrite(fd, &who, 1, 0) != 1)
    {
        // (a full disk: held all the same)
    }
    m_handle = fd;
#endif
    return State::Ours;
}

void Lock::Drop()
{
    if (m_handle == -1) return;
#ifdef _WIN32
    CloseHandle((HANDLE)m_handle);
#else
    close((int)m_handle);
#endif
    m_handle = -1;
}

bool JournalThere(const fs::path& root) { return !Nothing(JournalFile(root)); }

bool ReadJournal(const fs::path& root, Journal& out)
{
    try
    {
        const json j = json::parse(ReadText(JournalFile(root)));
        Journal r;
        r.version = j.at("version");
        r.start = j.at("start");
        r.updater = j.at("updater");
        r.why = j.at("why");
        r.forwards = j.at("forwards");
        r.finished = j.at("finished");
        r.tries = j.at("tries");
        for (const auto& e : j.at("files"))
            r.files.push_back({ SafeRelative(e.at("path")), e.at("before"), e.at("after"), e.at("exec"), e.at("execBefore") });
        for (const auto& e : j.at("removed")) r.removed.push_back({ SafeRelative(e.at(0)), e.at(1) });
        for (const auto& e : j.at("keyLists")) r.keyLists.push_back({ SafeRelative(e.at(0)), e.at(1) });
        for (const Journal::Entry& e : r.files)
            if (e.path.empty()) return false;
        if (r.files.empty() || r.start.empty()) return false;
        out = r;
        return true;
    }
    catch (const json::exception&) { return false; }
}

bool WriteJournal(const fs::path& root, const Journal& j)
{
    json files = json::array(), removed = json::array(), keyLists = json::array();
    for (const Journal::Entry& e : j.files)
        files.push_back({ { "path", e.path }, { "before", e.before }, { "after", e.after }, { "exec", e.exec }, { "execBefore", e.execBefore } });
    for (const auto& [path, hash] : j.removed) removed.push_back(json::array({ path, hash }));
    for (const auto& [path, hash] : j.keyLists) keyLists.push_back(json::array({ path, hash }));
    const json all = { { "version", j.version }, { "start", j.start }, { "updater", j.updater }, { "why", j.why }, { "forwards", j.forwards }, { "finished", j.finished },
                       { "tries", j.tries }, { "files", files }, { "removed", removed }, { "keyLists", keyLists } };
    if (g_applyMayWrite && !g_applyMayWrite()) return false;
    const std::string text = all.dump(1, ' ', false, json::error_handler_t::replace);
    const fs::path part = Ours(root) / "journal.part";
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        f << text;
        f.close();
        if (!f) return false;
    }
    Changed();
    if (!Flush(part)) return false;
    for (int i = 0; !Rename(part, JournalFile(root)); i++)
    {
        if (i == 20) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    Flush(Ours(root));
    return ReadText(JournalFile(root)) == text;   // (read back: a count that isn't kept would never end)
}

View LookAt(const fs::path& root, const Journal& j)
{
    View v;
    for (const Journal::Entry& e : j.files)
    {
        const fs::path place = root / Of(e.path);
        const std::string now = HashOf(place);
        v.now.push_back(now);
        const bool isNew = Right(now, e.after, place, e.exec), isOld = Right(now, e.before, place, e.execBefore);
        v.allNew &= isNew;
        v.allOld &= isOld;
        if (!isNew && !e.after.empty() && HashOf(Ours(root) / "new" / Of(e.path)) != e.after)
        {
            v.canNew = false;
            v.lost = e.path;
        }
        if (!isOld && !e.before.empty() && !HasOld(root, e.path, e.before)) v.canOld = false;
        v.unknown |= !now.empty() && now != e.after && now != e.before;
    }
    return v;
}

bool WholeRelease(const fs::path& root)
{
    std::map<std::string, ListedFile> list;
    if (!ParseList(ReadText(root / kListFile), list)) return false;
    return std::all_of(list.begin(), list.end(), [&](const auto& f) {
        const fs::path place = root / Of(f.first);
        return IsKeyList(f.first) ? !Nothing(place) : Right(HashOf(place), f.second.sha256, place, f.second.exec);
    });
}

bool Settled(const fs::path& root, const Journal& j, const View& v)
{
    return (j.finished && (v.allNew || (v.allOld && !j.forwards))) || (v.unknown && AnotherRelease(root, j));
}

Report Apply(const fs::path& root, const fs::path& self, bool finishOnly, const LogFn& log)
{
    Journal j;
    Report o;
    const bool journal = JournalThere(root), read = journal && ReadJournal(root, j);
    if (journal && !finishOnly && (read ? Settled(root, j, LookAt(root, j)) : WholeRelease(root)))
    {
        // (all done, and only not cleared up: v0.1.66 and before don't know this folder)
        FlushFolders(root, j);
        ClearUp(root);
        j = {};
    }
    else if (journal)
    {
        // An earlier update comes first, always; the plan in update/ was made without knowing of it, so it is left
        if (!read)
        {
            o.result = WholeRelease(root) ? Result::Dropped : Result::Stuck;
            o.why = "its journal can't be read";
            return o;
        }
        log("finishing the update to " + j.version + (j.forwards ? "" : ": putting the old files back"));
        return Resolve(root, j, log);
    }
    if (finishOnly) return o;
    if (!Prepare(root, self, j, o.why))
    {
        log("nothing was changed: " + o.why);
        o.version = j.version;
        o.start = j.start;
        std::error_code ec;
        fs::remove_all(root / "update" / "copies", ec);
        ClearUp(root);
        return o;
    }
    log("updating to " + j.version);
    return Resolve(root, j, log);
}

void ClearUp(const fs::path& root)
{
    std::error_code ec;
    Journal j;
    std::set<std::string> known;
    if (ReadJournal(root, j))
        for (const Journal::Entry& e : j.files) known.insert({ e.before, e.after });
    for (const auto& [path, hash] : j.removed) known.insert(hash);
    std::vector<std::string> paths;
    for (const Journal::Entry& e : j.files) paths.push_back(e.path);
    for (const auto& [path, hash] : j.removed) paths.push_back(path);
    for (const std::string& path : paths) fs::remove(Beside(root / Of(path)), ec);
    std::vector<fs::path> aside;
    for (fs::directory_iterator it(Ours(root) / "aside", ec), end; !ec && it != end; it.increment(ec)) aside.push_back(it->path());
    for (const fs::path& p : aside)
        if (const std::string hash = HashOf(p); !hash.empty() && known.count(hash) && fs::remove(p, ec)) Changed();
    fs::remove(Ours(root) / "aside", ec);   // (stays while something is in it)
    fs::remove(JournalFile(root), ec);      // (before the copies: without it they are only rubbish)
    Flush(Ours(root));
    Changed();
    for (const char* name : { "new", "backup", "whole", "journal.part", kUpdaterFile })
    {
        fs::remove_all(Ours(root) / name, ec);
        Changed();
    }
}
}   // namespace update
