// SPDX-License-Identifier: GPL-3.0-or-later
// Files: the console's folders (Options::folders) are folders on the PC. A program can't leave them.
// Reading takes a fixed guest time, however slow the PC's disk is, and the data is there only afterwards.
//
// Saves stay whole, whenever the program or the PC's is ended:
// - What a program changes in a file lies beside it (<name>.recomparch-new) from the first change on, and takes its place when
//   the last one who may write closes it. Only the program itself sees the new contents before that.
// - A file that stays open is put in its place every few seconds. One that is written anew over an old one only when
//   nothing was written to it for half a minute and it is at least as long as the old one: until then it is more likely a slow save,
//   which must not go over the whole one before it is done. At Stop never. (So a log that is begun anew and never closed can be lost.)
// - A removed file is hidden from the program, and goes for good when a new one takes its place, or a few seconds later.
// - Renaming, flushing and trying again is platform/save_file.h's. None of our streams is open on a file meanwhile (WhileClosed).
// - Stop: a program that is writing may go on for a moment (Files_BeingSaved). What is unfinished then is thrown away.
//
// A game's own folder is two on the PC (Options::behind): in front the player's, behind it the game as it was installed, which is only
// read. A file that is only behind comes to the front when the program begins to write to it. It can't rename one there. When it
// removes one, or renames one that came to the front, an empty file in its place in front (<name>.recomparch-del) says that the one behind stays hidden.
#include "lv2.h"

#include "../../platform/save_file.h"
#include "../../platform/utf8_path.h"

#include <algorithm>
#include <deque>
#include <cstdio>
#include <map>
#include <memory>
#include <set>

namespace ps3::lv2
{
namespace
{
namespace fs = std::filesystem;
constexpr uint32_t kWriteOnly = 1, kAccess = 3, kCreate = 0100, kExclusive = 0200, kTruncate = 01000, kAppend = 02000;
constexpr uint32_t kBlock = 4096;

struct Open
{
    std::FILE* file = nullptr;
    bool readable = false, writable = false, append = false;
    fs::path path;
    uint64_t written = 0; // when last, or when it was opened
    bool kept = false;    // it stayed open so long that its file was put in its place meanwhile
    // a folder instead: what is in it, read when it was opened
    bool folder = false;
    std::vector<std::pair<std::string, uint8_t>> names;
    size_t next = 0;
};
std::map<uint32_t, Open> s_open;
constexpr uint32_t kFirst = 3, kMost = 255; // 0 to 2 belong to the console output
constexpr uint64_t kStillSaving = kUnitsPerSecond; // a file open for writing that nothing was written to for so long: the program just keeps it open
constexpr uint64_t kSettled = 5 * kUnitsPerSecond; // after so long a file that stays open is put in its place, and a removed one goes for good
constexpr uint64_t kSlowSave = 30 * kUnitsPerSecond; // a file written anew over an old one gets so long after its last write to be closed
constexpr uint64_t kNoSave = 256 << 20;            // larger ones are no saves: a second copy would take the room and the time of a game's data

const char* const kBeside = ".recomparch-new";
const char* const kGone = ".recomparch-del"; // (no longer than kBeside: every name that can be saved can be hidden, too)
fs::path Beside(fs::path p) { return p += kBeside; }
fs::path Gone(fs::path p) { return p += kGone; }
bool IsOurs(const fs::path& p)
{
    const auto has = [&](const char* what) { return p.filename().native().find(fs::path(what).native()) != fs::path::string_type::npos; };
    return has(kBeside) || has(kGone) || SaveFile_IsHelper(p);
}
bool SameFile(const fs::path& a, const fs::path& b)
{
#ifdef _WIN32
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
#else
    return a == b;
#endif
}
struct ByName
{
    bool operator()(const fs::path& a, const fs::path& b) const
    {
#ifdef _WIN32
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
#else
        return a.native() < b.native();
#endif
    }
};
struct Change // of a file's contents, which lie beside it
{
    uint64_t begun = 0, written = 0;
    bool failed = false; // something couldn't be written
    bool kept = false;   // by a program that keeps it open: an earlier state of these contents is in its place
    bool empty = false;  // nothing was written yet: the time counts from the first write, not from the opening
    bool over = false;   // it was begun empty, and there is an old one
    uint64_t old = 0;    // how long that is
    bool whole = false;  // closed, but another program (of the PC) kept it out of its place
};
std::map<fs::path, Change, ByName> s_changes;
struct Removed
{
    uint64_t since = 0;
    bool again = false; // the program began to write a new one here. Until one is whole, the old one is all there is
    bool behind = false; // the game's own lies behind it, and must not show again
};
std::map<fs::path, Removed, ByName> s_removed; // files and folders that are gone for the program only
std::set<fs::path, ByName> s_kept; // whole files that wait for the next start: KeepWhole
uint64_t s_moved = 0;                           // when a file last got another name: often a save that makes room for the new one
bool s_any_moved = false;

bool IsOpen(const fs::path& p)
{
    return std::any_of(s_open.begin(), s_open.end(), [&](const auto& o) { return !o.second.folder && SameFile(o.second.path, p); });
}
bool IsWritten(const fs::path& p) // somebody has it open who may write
{
    return std::any_of(s_open.begin(), s_open.end(), [&](const auto& o) { return o.second.writable && SameFile(o.second.path, p); });
}
fs::path Real(const fs::path& p) { return s_changes.count(p) ? Beside(p) : p; } // where a file's contents are now
bool There(const fs::path& p) // for the program
{
    std::error_code e;
    if (s_changes.count(p)) return true;
    for (fs::path up = p; !s_removed.empty(); up = up.parent_path())
    {
        if (s_removed.count(up)) return false;
        if (up == up.parent_path()) break;
    }
    return fs::exists(p, e);
}
bool Within(const fs::path& p, const fs::path& folder) // or the folder itself
{
    return std::mismatch(folder.begin(), folder.end(), p.begin(), p.end(), SameFile).first == folder.end();
}
std::FILE* OpenStream(const fs::path& p, const char* mode) { return SaveFile_Open(p, mode); }
int Seek(std::FILE* f, int64_t at, int from)
{
#ifdef _WIN32
    return _fseeki64(f, at, from);
#else
    return fseeko(f, off_t(at), from);
#endif
}
int64_t Tell(std::FILE* f)
{
#ifdef _WIN32
    return _ftelli64(f);
#else
    return int64_t(ftello(f));
#endif
}
// All of the program's streams of a file are closed, something is done with it, and they go on where they were. So nothing of
// ours is ever open on a file that is renamed, which Windows wouldn't have.
template <typename Work> void WhileClosed(const fs::path& p, Work work)
{
    std::vector<std::pair<Open*, int64_t>> streams;
    for (auto& [number, o] : s_open)
        if (!o.folder && o.file && SameFile(o.path, p))
        {
            streams.emplace_back(&o, Tell(o.file));
            if (std::fclose(o.file) != 0 && o.writable)
                if (const auto c = s_changes.find(p); c != s_changes.end()) c->second.failed = true;
            o.file = nullptr;
        }
    work();
    for (const auto& [o, at] : streams)
    {
        o->file = OpenStream(Real(p), o->writable ? "r+b" : "rb");
        if (o->file) Seek(o->file, at, SEEK_SET);
        else Log("a file couldn't be opened again: " + PathShown(p));
    }
}
void RemoveBeside(const fs::path& p)
{
    std::error_code e;
    if (fs::is_regular_file(fs::symlink_status(Beside(p), e))) fs::remove(Beside(p), e); // (a folder of that name isn't ours)
}
// Before the first change: from now on the contents lie beside the file. copy: they begin as they are
bool BeginChange(const fs::path& p, bool copy)
{
    if (s_changes.count(p)) return true;
    std::error_code e;
    if (copy && fs::file_size(p, e) > kNoSave && !e) return true; // (changed where it is)
    WhileClosed(p, [&] {
        if (copy) fs::copy_file(p, Beside(p), fs::copy_options::overwrite_existing, e);
        else if (std::FILE* const f = OpenStream(Beside(p), "wb")) std::fclose(f);
        else e = std::make_error_code(std::errc::permission_denied);
        if (e) RemoveBeside(p); // (no room, for one: the old one stays)
        else s_changes[p] = { Now(), Now() };
    });
    return !e;
}
void ThrowAway(const fs::path& p)
{
    WhileClosed(p, [&] {
        s_changes.erase(p);
        RemoveBeside(p);
    });
}
// The new contents take the old ones' place. false: they couldn't, and still lie beside it
bool PutInPlace(const fs::path& p, int patience_ms)
{
    bool done = false;
    WhileClosed(p, [&] {
        if (s_changes[p].failed) return;
        std::string why;
        done = SaveFile_TakePlace(Beside(p), p, &why, patience_ms);
        if (done) s_changes.erase(p), s_removed.erase(p);
        if (done && s_kept.erase(p)) SaveFile_Forget(p); // (an older one)
        if (!done) Log("a file couldn't be put in its place, " + PathShown(p) + ": " + why);
    });
    return done;
}
// Before something newer is written: a whole save that couldn't be put in its place is kept for the next start, so that it isn't lost if
// the newer one isn't finished. copy: the newer one begins as this one is
void KeepWhole(const fs::path& p, bool copy)
{
    if (const auto c = s_changes.find(p); c == s_changes.end() || !c->second.whole) return;
    WhileClosed(p, [&] {
        const fs::path second = Beside(p) += "2";
        std::error_code e;
        std::string why;
        s_changes[p].whole = false;
        if (copy && !fs::copy_file(Beside(p), second, fs::copy_options::overwrite_existing, e)) return; // (no room: it goes on in the one there is)
        if (SaveFile_Commit(Beside(p), p, &why, { .keep = true, .wait_ms = 0 }))
        {
            s_changes.erase(p), s_removed.erase(p);
            fs::remove(second, e);
            return;
        }
        s_kept.insert(p);
        if (copy) fs::rename(second, Beside(p), e);
        else if (std::FILE* const f = OpenStream(Beside(p), "wb")) std::fclose(f);
    });
}
// The same for one the program removes: if it was only to make room, the next start still finds the last whole one
void KeepRemoved(const fs::path& p)
{
    if (!s_changes[p].whole) return ThrowAway(p);
    std::string why;
    if (!SaveFile_Commit(Beside(p), p, &why, { .keep = true, .wait_ms = 0 })) s_kept.insert(p);
    s_changes.erase(p);
}
// At the first look into a folder: what an earlier run of the game saved last and couldn't put in its place
std::set<fs::path, ByName> s_looked;
void LookFor(const fs::path& folder)
{
    std::error_code e;
    if (!s_looked.insert(folder).second || !fs::is_directory(folder, e)) return;
    for (const SaveFileFound& f : SaveFile_RecoverFolder(folder, {}, 0))
    {
        if (f.state == SaveFileFound::Restored) Log("an earlier save is in its place now: " + PathShown(f.save));
        if (f.state == SaveFileFound::NotUsed) Log("an earlier save isn't used, " + PathShown(f.save) + " has changed since: it is " + PathShown(f.file.filename()));
        if (f.state != SaveFileFound::Waiting) continue;
        fs::rename(f.file, Beside(f.save), e); // (still in use: the program sees it all the same)
        if (!e) s_changes[f.save] = {}, s_changes[f.save].whole = true;
    }
}
// From now on the game's own file behind this place stays hidden, in later runs, too. (Where there is one in front, that counts all the same.)
bool Hide(const fs::path& p)
{
    std::FILE* const f = OpenStream(Gone(p), "wb");
    return f && std::fclose(f) == 0;
}
// What the program removed in this place goes for good. false: something is still there
bool Settle(const fs::path& p)
{
    std::vector<fs::path> gone;
    for (const auto& [path, how] : s_removed)
        if (Within(path, p)) gone.push_back(path);
    std::sort(gone.begin(), gone.end(), [](const fs::path& a, const fs::path& b) { return a.native().size() > b.native().size(); }); // (the inside first)
    bool all = true;
    for (const fs::path& path : gone)
    {
        if (s_removed.at(path).behind && !Hide(path)) // (first, so that at no moment the one behind shows)
        {
            all = false;
            continue;
        }
        std::error_code e;
        if (fs::is_directory(path, e))
            for (const auto& entry : fs::directory_iterator(path, e)) // (left by a program that was ended while it saved)
                if (IsOurs(entry.path())) fs::remove(entry.path(), e);
        if (!fs::is_directory(path, e)) SaveFile_Forget(path);
        fs::remove(path, e);
        if (e) all = false;
        else s_removed.erase(path);
    }
    return all;
}

std::vector<std::string> PartsOf(const std::string& folder)
{
    std::vector<std::string> parts;
    for (size_t at = 0; at < folder.size();)
    {
        const size_t end = std::min(folder.find('/', at), folder.size());
        if (end > at) parts.push_back(folder.substr(at, end - at));
        at = end + 1;
    }
    return parts;
}
struct Place // of a console path on the PC
{
    fs::path front;     // empty: it leads nowhere
    fs::path behind;    // where the game's own is, if it could have one (Options::behind)
    bool itself = false; // one of the console's folders themselves, not something in it
    bool disc = false;  // nothing can be changed here
};
// ".." never gets above the console folder.
Place OnThePc(const std::string& path)
{
    Place place;
    std::vector<std::string> parts;
    for (size_t at = 0; at < path.size();)
    {
        const size_t end = std::min(path.find('/', at), path.size());
        const std::string part = path.substr(at, end - at);
        at = end + 1;
        if (part.empty() || part == ".") continue;
        if (part == "..")
        {
            if (parts.empty()) return place;
            parts.pop_back();
            continue;
        }
        // what a PC would take for something else: a drive, another folder, a stream
        if (part.find_first_of("\\:") != std::string::npos || part.find('\0') != std::string::npos) return place;
        parts.push_back(part);
    }
    const auto lies_in = [&](const std::vector<std::string>& root) { return root.size() <= parts.size() && std::equal(root.begin(), root.end(), parts.begin()); };
    // (the longest of those that fit: /dev_hdd0/game/X before /dev_hdd0)
    const auto find = [&](const std::vector<std::pair<std::string, fs::path>>& folders, fs::path& to) {
        size_t best = 0;
        for (const auto& [name, folder] : folders)
            if (const std::vector<std::string> root = PartsOf(name); lies_in(root) && root.size() > best)
            {
                best = root.size();
                to = folder;
            }
        for (size_t k = best; best && k < parts.size(); k++) to /= PathFromUtf8(parts[k]);
        return best;
    };
    place.itself = find(g_options.folders, place.front) == parts.size();
    if (!place.front.empty()) find(g_options.behind, place.behind);
    place.disc = std::any_of(g_options.discs.begin(), g_options.discs.end(), [&](const std::string& d) { return lies_in(PartsOf(d)); });
    return place;
}
bool OnlyBehind(const Place& p) // the game's own file, which the program has never changed
{
    std::error_code e;
    return !p.behind.empty() && !There(p.front) && !s_removed.count(p.front) && fs::exists(p.behind, e) && !fs::exists(Gone(p.front), e);
}
// The folders above it, if so far they are only behind
void BringFolders(const Place& p)
{
    std::error_code e;
    if (!p.behind.empty() && !There(p.front.parent_path()) && fs::is_directory(p.behind.parent_path(), e)) fs::create_directories(p.front.parent_path(), e);
}
Place Locate(uint32_t address)
{
    const Place p = OnThePc(ReadText(address));
    if (!p.front.empty() && !p.itself) LookFor(p.front.parent_path());
    return p;
}
// To look at, not to change: in front or behind, whichever is there
fs::path Path(uint32_t address, bool* folder_itself = nullptr)
{
    const Place p = Locate(address);
    if (folder_itself) *folder_itself = p.itself;
    return OnlyBehind(p) ? p.behind : p.front;
}

} // namespace

fs::path Files_OnThePc(const std::string& console_path)
{
    const Place place = OnThePc(console_path);
    const fs::path& p = place.front;
    // (whoever asks for this looks at the PC's files directly: what the program removed there is gone now)
    std::vector<fs::path> about;
    for (const auto& [path, how] : s_removed)
        if (Within(p, path) || Within(path, p)) about.push_back(path);
    for (const fs::path& path : about) Settle(path);
    return OnlyBehind(place) ? place.behind : p;
}
fs::path Files_Behind(const std::string& console_path) { return OnThePc(console_path).behind; }
std::vector<uint8_t> Files_Whole(const std::string& console_path, size_t most)
{
    const Place place = OnThePc(console_path);
    const fs::path p = OnlyBehind(place) ? place.behind : place.front;
    std::vector<uint8_t> bytes;
    if (p.empty() || !There(p)) return bytes;
    if (std::FILE* const f = OpenStream(Real(p), "rb"))
    {
        bytes.resize(most + 1);
        bytes.resize(std::fread(bytes.data(), 1, bytes.size(), f));
        std::fclose(f);
        if (bytes.size() > most) bytes.clear();
    }
    return bytes;
}

namespace
{
uint32_t ErrorOf(const std::error_code& e)
{
    if (e == std::errc::no_such_file_or_directory) return kNoSuchFile;
    if (e == std::errc::file_exists) return kExists;
    if (e == std::errc::directory_not_empty) return kNotEmpty;
    if (e == std::errc::permission_denied || e == std::errc::operation_not_permitted) return kNoAccess;
    if (e == std::errc::not_a_directory) return kNotAFolder;
    if (e == std::errc::is_a_directory) return kIsFolder;
    return kIoError;
}

// How long the console's disk takes: a fixed time to get going and 50 MB a second (unsettled, not measured)
void DiskTime(uint64_t bytes) { Sleep(Now() + kUnitsPerSecond / 10000 + bytes * (kUnitsPerSecond / 50'000'000)); }

uint32_t NewNumber()
{
    for (uint32_t k = kFirst; k <= kMost; k++)
        if (!s_open.count(k)) return k;
    return 0;
}

uint32_t OpenFile(uint32_t path, uint32_t flags, uint32_t answer)
{
    const Place place = Locate(path);
    fs::path p = place.front;
    const bool itself = place.itself;
    if (p.empty()) return kNoSuchFile;
    const uint32_t access = flags & kAccess;
    if (access == kAccess) return kInvalid;
    std::error_code e;
    if (place.disc && (access || ((flags & kCreate) && !There(p)))) return There(p) || (flags & kCreate) ? kReadOnly : kNoSuchFile;
    if (OnlyBehind(place))
    {
        if (fs::is_directory(place.behind, e)) return kIsFolder;
        if ((flags & kCreate) && (flags & kExclusive)) return kExists;
        if (!access) p = place.behind;
        else
        {
            // it comes to the front as it is, whole or not at all
            BringFolders(place);
            std::string why;
            fs::copy_file(place.behind, Beside(p), fs::copy_options::overwrite_existing, e);
            if (!e) fs::permissions(Beside(p), fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::add, e); // (the installed one may be read-only: a copy is, too)
            if (e || !SaveFile_TakePlace(Beside(p), p, &why, 200)) return RemoveBeside(p), kNoAccess;
        }
    }
    else if (flags & kCreate) BringFolders(place);
    const bool exists = There(p);
    if (itself || (exists && !s_changes.count(p) && fs::is_directory(p, e))) return kIsFolder;
    if (exists && (flags & kCreate) && (flags & kExclusive)) return kExists;
    if (!exists && (!(flags & kCreate) || !There(p.parent_path()))) return kNoSuchFile;
    const uint32_t number = NewNumber();
    if (!number) return kTooManyOpen;
    Open o;
    o.readable = access != kWriteOnly;
    o.writable = access != 0;
    o.append = flags & kAppend;
    o.path = p;
    o.written = Now();
    const bool fresh = !exists || ((flags & kTruncate) && o.writable);
    if (fresh)
    {
        // (the old one, if there is one, has to be one that may be written: replacing it asks nobody)
        if (!exists && s_removed.count(p) && fs::is_directory(p, e) && !Settle(p)) return kNoAccess;
        if (!s_changes.count(p) && fs::exists(p, e))
        {
            std::FILE* const old = OpenStream(p, "r+b");
            if (!old) return kNoAccess;
            std::fclose(old);
        }
        // The old one may lie only behind: the game's own, removed a moment ago. It is all there is until the new one is whole, like one in front
        bool own = false;
        if (const auto old = s_removed.find(p); old != s_removed.end()) old->second.again = true, own = old->second.behind;
        KeepWhole(p, false);
        if (!BeginChange(p, false)) return kNoAccess;
        s_changes[p] = { Now(), Now() };
        s_changes[p].empty = true, s_changes[p].over = own || fs::exists(p, e);
        if (s_changes[p].over) s_changes[p].old = fs::file_size(fs::exists(p, e) ? p : place.behind, e);
    }
    // opened for both, so that one stream serves; what the program may do is checked here
    o.file = OpenStream(Real(p), fresh ? "w+b" : o.writable ? "r+b" : "rb");
    if (!o.file) return kNoAccess;
    const bool writable = o.writable;
    s_open[number] = std::move(o);
    if (fresh && !writable) PutInPlace(p, 100); // (an empty new file, only to be read: nobody will finish it)
    Write<uint32_t>(answer, number);
    DiskTime(0);
    return kOk;
}
Open* Get(uint32_t number, bool folder = false)
{
    const auto o = s_open.find(number);
    return o == s_open.end() || o->second.folder != folder || (!folder && !o->second.file) ? nullptr : &o->second;
}
uint32_t Close(uint32_t number)
{
    const auto at = s_open.find(number);
    if (at == s_open.end() || at->second.folder) return kBadFile;
    const Open was = at->second;
    bool ok = was.file && std::fclose(was.file) == 0;
    s_open.erase(at);
    if (const auto c = s_changes.find(was.path); c != s_changes.end())
    {
        if (!ok && was.writable) c->second.failed = true;
        const bool failed = c->second.failed;
        if (was.writable && failed) ok = false; // (the program is told)
        if (!IsWritten(was.path))
        {
            if (failed) ThrowAway(was.path); // (the old one stays)
            else if (!PutInPlace(was.path, 200))
                s_changes[was.path].whole = true; // (the program sees it, and it is tried again)
        }
    }
    if (was.writable && Threads_Stopping()) Sleep(Now()); // (a change of turns: it ends here, before it begins with the next file)
    return ok ? kOk : kIoError;
}
uint32_t ReadFile(uint32_t number, uint32_t to, uint64_t size, uint32_t answer)
{
    const Open* o = Get(number);
    if (!o || !o->readable) return kBadFile;
    if (!Memory_Usable(to, size)) return kBadAddress;
    DiskTime(size);
    o = Get(number); // (other threads were at work meanwhile)
    if (!o || !Memory_Usable(to, size)) return kBadFile;
    std::fflush(o->file);
    const size_t got = std::fread(g_memory + to, 1, size_t(size), o->file);
    if (std::ferror(o->file)) return kIoError;
    if (answer) Write<uint64_t>(answer, got);
    return kOk;
}
uint32_t WriteFile(uint32_t number, uint32_t from, uint64_t size, uint32_t answer)
{
    if (!Memory_Usable(from, size)) return kBadAddress;
    if (number == 1 || number == 2)
    {
        if (g_options.print) g_options.print(int(number), reinterpret_cast<const char*>(g_memory + from), size_t(size));
        if (answer) Write<uint64_t>(answer, size);
        return kOk;
    }
    Open* o = Get(number);
    if (!o || !o->writable) return kBadFile;
    o->written = Now();
    DiskTime(size);
    o = Get(number);
    if (!o || !Memory_Usable(from, size)) return kBadFile;
    KeepWhole(o->path, true);
    if (!s_changes.count(o->path))
    {
        const bool begun = BeginChange(o->path, true);
        if (!o->file) return kBadFile;
        if (!begun) return kIoError;
        if (const auto c = s_changes.find(o->path); c != s_changes.end()) c->second.kept = o->kept;
    }
    const auto change = s_changes.find(o->path);
    Seek(o->file, 0, o->append ? SEEK_END : SEEK_CUR); // (C wants this between reading and writing)
    const size_t put = std::fwrite(g_memory + from, 1, size_t(size), o->file);
    o->written = Now();
    const bool good = std::fflush(o->file) == 0 && put == size;
    if (change != s_changes.end())
    {
        if (change->second.empty) change->second.empty = false, change->second.begun = Now();
        change->second.written = Now();
        if (!good) change->second.failed = true;
    }
    if (!good) return kIoError;
    if (answer) Write<uint64_t>(answer, put);
    return kOk;
}
uint32_t SeekFile(uint32_t number, int64_t offset, int32_t from, uint32_t answer)
{
    const Open* const o = Get(number);
    if (!o) return kBadFile;
    if (from < 0 || from > 2) return kInvalid;
    const int64_t before = Tell(o->file);
    if (Seek(o->file, offset, from == 0 ? SEEK_SET : from == 1 ? SEEK_CUR : SEEK_END) != 0) return Seek(o->file, before, SEEK_SET), kInvalid;
    if (answer) Write<uint64_t>(answer, uint64_t(Tell(o->file)));
    return kOk;
}
uint32_t Flush(uint32_t number)
{
    const Open* const o = Get(number);
    return !o ? kBadFile : std::fflush(o->file) == 0 ? kOk : kIoError;
}

uint32_t Describe(const fs::path& p, uint32_t at)
{
    if (!Memory_Usable(at, 52)) return kBadAddress;
    std::error_code e;
    const fs::file_status s = fs::status(p, e);
    if (!fs::exists(s)) return kNoSuchFile;
    const bool folder = fs::is_directory(s);
    const uint64_t size = folder ? kBlock : fs::file_size(p, e);
    int64_t time = 0;
    if (const auto t = fs::last_write_time(p, e); !e)
        time = std::chrono::duration_cast<std::chrono::seconds>(t - fs::file_time_type::clock::now() + std::chrono::system_clock::now().time_since_epoch()).count();
    Write<uint32_t>(at, (folder ? 0040000u : 0100000u) | (folder ? 0777u : 0666u));
    Write<uint32_t>(at + 4, 0);
    Write<uint32_t>(at + 8, 0);
    for (uint32_t k = 0; k < 3; k++) Write<int64_t>(at + 12 + 8 * k, time);
    Write<uint64_t>(at + 36, size);
    Write<uint64_t>(at + 44, kBlock);
    return kOk;
}
uint32_t Stat(uint32_t path, uint32_t at)
{
    const fs::path p = Path(path);
    return p.empty() || !There(p) ? kNoSuchFile : Describe(Real(p), at);
}
uint32_t FStat(uint32_t number, uint32_t at)
{
    const Open* const o = Get(number);
    if (!o) return kBadFile;
    std::fflush(o->file);
    return Describe(Real(o->path), at);
}
uint32_t Chmod(uint32_t path, uint32_t)
{
    const fs::path p = Path(path);
    return !p.empty() && There(p) ? kOk : kNoSuchFile;
}
uint32_t MakeFolder(uint32_t path, uint32_t)
{
    const Place place = Locate(path);
    const fs::path& p = place.front;
    if (p.empty()) return kNoSuchFile;
    std::error_code e;
    if (place.itself || There(p) || OnlyBehind(place)) return kExists;
    if (place.disc) return kReadOnly;
    BringFolders(place);
    if (!There(p.parent_path())) return kNoSuchFile;
    if (s_removed.count(p))
    {
        if (fs::is_directory(p, e)) return s_removed.erase(p), kOk; // (what was in it stays removed)
        if (!Settle(p)) return kNoAccess;
    }
    if (fs::create_directory(p, e)) return kOk;
    return ErrorOf(e);
}
uint32_t RemoveFolder(uint32_t path)
{
    const Place place = Locate(path);
    const fs::path& p = place.front;
    std::error_code e;
    if (OnlyBehind(place) || (!p.empty() && place.disc && There(p))) return kReadOnly;
    if (p.empty() || !There(p)) return kNoSuchFile;
    if (place.itself) return kNotAllowed;
    if (fs::is_directory(place.behind, e)) return kNotEmpty; // (the game's own files are in it)
    if (s_changes.count(p) || !fs::is_directory(p, e)) return kNotAFolder;
    bool removed = false; // something in it, a moment ago
    std::vector<fs::path> left; // by a program that was ended while it saved: nothing the console knows of
    for (const auto& entry : fs::directory_iterator(p, e))
    {
        const std::string name = PathToUtf8(entry.path().filename());
        if (s_removed.count(entry.path())) removed = true;
        else if (!IsOurs(entry.path()) || s_changes.count(p / PathFromUtf8(name.substr(0, name.size() - std::strlen(kBeside))))) return kNotEmpty;
        else left.push_back(entry.path());
    }
    for (const fs::path& f : left) fs::remove(f, e);
    if (removed) return s_removed[p] = { Now() }, kOk;
    return fs::remove(p, e) ? kOk : ErrorOf(e);
}
uint32_t RemoveFile(uint32_t path)
{
    const Place place = Locate(path);
    const fs::path& p = place.front;
    std::error_code e;
    if (OnlyBehind(place) && !place.disc && fs::is_regular_file(place.behind, e)) // it stays as it was installed; the program doesn't see it any more
    {
        if (IsOpen(place.behind)) return kBusy;
        if (Gone(p).filename().native().size() > 255) return kIoError; // (no room for the mark: it would come back)
        BringFolders(place);
        // hidden for good only later (Settle), like one in front: if the program is ended while it writes a new one, this one is there again
        return s_removed[p] = { Now(), false, true }, kOk;
    }
    if (OnlyBehind(place) || (!p.empty() && place.disc && There(p))) return kReadOnly;
    if (p.empty() || !There(p)) return kNoSuchFile;
    if (!s_changes.count(p) && fs::is_directory(p, e)) return kIsFolder;
    if (IsOpen(p)) return kBusy; // (Windows can't, so nobody can)
    if (s_changes.count(p)) KeepRemoved(p); // (closed, but it couldn't be put in its place)
    const bool behind = !place.behind.empty() && fs::is_regular_file(place.behind, e);
    const bool there = fs::exists(p, e);
    if (behind && (!there || fs::file_size(p, e) > kNoSave) && !Hide(p)) return kIoError;
    if (!there) return kOk;
    if (fs::file_size(p, e) > kNoSave) return fs::remove(p, e) ? kOk : ErrorOf(e);
    s_removed[p] = { Now(), false, behind };
    return kOk;
}
uint32_t Rename(uint32_t from, uint32_t to)
{
    const Place source = Locate(from), target = Locate(to);
    const fs::path &a = source.front, &b = target.front;
    const bool a_itself = source.itself, b_itself = target.itself;
    std::error_code e;
    if (OnlyBehind(source) || (!a.empty() && source.disc && There(a)) || (!b.empty() && target.disc)) return kReadOnly;
    if (OnlyBehind(target)) return kExists;
    if (!b.empty()) BringFolders(target);
    if (a.empty() || b.empty() || !There(a) || !There(b.parent_path())) return kNoSuchFile;
    if (a_itself || b_itself) return kNotAllowed;
    if (There(b)) return kExists;
    if (!source.behind.empty() && fs::is_directory(source.behind, e)) return kReadOnly; // (the game's own files are in it, and stay where they are)
    for (const auto& [number, o] : s_open) // the file itself, or one somewhere in the folder (Windows can't, so nobody can)
        if (!o.folder && std::mismatch(a.begin(), a.end(), o.path.begin(), o.path.end()).first == a.end()) return kBusy;
    const SaveWriting writing; // (what is in the folder, then its name)
    std::vector<fs::path> unplaced; // closed, but they couldn't be put in their place yet
    for (const auto& [path, change] : s_changes)
        if (Within(path, a)) unplaced.push_back(path);
    for (const fs::path& path : unplaced)
        if (!PutInPlace(path, 200)) return kBusy;
    if (fs::is_directory(a, e) || fs::is_directory(b, e))
    {
        // (whole folders: what was removed in them and in the new place goes first)
        if (!Settle(a) || !Settle(b)) return kBusy;
        std::string why;
        return SaveFile_Rename(a, b, &why, 200) ? (s_moved = Now(), s_any_moved = true, kOk) : (Log("a folder couldn't get its new name, " + PathShown(b) + ": " + why), kBusy);
    }
    if (!source.behind.empty() && fs::is_regular_file(source.behind, e) && !Hide(a)) return kIoError; // (else the game's own would show again under the old name)
    if (std::string why; !SaveFile_TakePlace(a, b, &why, 200))
    {
        // Another program holds the one that was there until a moment ago: this one waits beside it, as if it had been written there
        Log("a file couldn't get its new name yet, " + PathShown(b) + ": " + why);
        const auto old = s_removed.find(b);
        if (old == s_removed.end()) return kBusy;
        RemoveBeside(b);
        fs::rename(a, Beside(b), e);
        if (e) return kBusy;
        old->second.again = true;
        s_changes[b] = { Now(), Now() };
        s_changes[b].whole = true;
        return kOk;
    }
    s_moved = Now(), s_any_moved = true; // (not for one that only waits for its place: it can't get any further)
    s_removed.erase(b); // (if it was there until a moment ago, the new one took its place in one step)
    return kOk;
}

uint32_t OpenFolder(uint32_t path, uint32_t answer)
{
    const Place place = Locate(path);
    const fs::path p = OnlyBehind(place) ? place.behind : place.front;
    std::error_code e;
    if (p.empty() || !There(p)) return kNoSuchFile;
    if (s_changes.count(p) || !fs::is_directory(p, e)) return kNotAFolder;
    LookFor(p);
    const uint32_t number = NewNumber();
    if (!number) return kTooManyOpen;
    Open o;
    o.folder = true;
    o.path = p;
    for (const auto& entry : fs::directory_iterator(p, e))
        if (const std::string name = PathToUtf8(entry.path().filename()); !IsOurs(entry.path()) && !s_removed.count(entry.path())) o.names.emplace_back(name, uint8_t(entry.is_directory() ? 1 : 2));
    for (const auto& [path, change] : s_changes) // new ones that lie only beside their place yet
        if (SameFile(path.parent_path(), p) && (s_removed.count(path) || !fs::exists(path, e))) o.names.emplace_back(PathToUtf8(path.filename()), 2);
    if (p != place.behind && fs::is_directory(place.behind, e)) // the game's own, where the program hasn't one of its own instead
        for (const auto& entry : fs::directory_iterator(place.behind, e))
        {
            const fs::path front = p / entry.path().filename();
            if (!There(front) && !s_removed.count(front) && !fs::exists(Gone(front), e)) o.names.emplace_back(PathToUtf8(entry.path().filename()), uint8_t(entry.is_directory() ? 1 : 2));
        }
    std::sort(o.names.begin(), o.names.end()); // the same order on every PC
    o.names.insert(o.names.begin(), { { ".", 1 }, { "..", 1 } });
    s_open[number] = std::move(o);
    Write<uint32_t>(answer, number);
    return kOk;
}
uint32_t ReadFolder(uint32_t number, uint32_t at, uint32_t answer)
{
    Open* const o = Get(number, true);
    if (!o) return kBadFile;
    if (!Memory_Usable(at, 258)) return kBadAddress;
    std::memset(g_memory + at, 0, 258);
    if (o->next == o->names.size()) return Write<uint64_t>(answer, 0), kOk;
    const auto& [name, type] = o->names[o->next++];
    const size_t length = std::min<size_t>(name.size(), 255);
    g_memory[at] = type; // (unsettled: 1 folder, 2 file)
    g_memory[at + 1] = uint8_t(length);
    std::memcpy(g_memory + at + 2, name.data(), length);
    Write<uint64_t>(answer, 258);
    return kOk;
}
uint32_t CloseFolder(uint32_t number)
{
    if (!Get(number, true)) return kBadFile;
    s_open.erase(number);
    return kOk;
}

uint32_t TtyWrite(int32_t channel, uint32_t from, uint32_t size, uint32_t answer)
{
    if (!Memory_Usable(from, size)) return kBadAddress;
    if (g_options.print) g_options.print(channel, reinterpret_cast<const char*>(g_memory + from), size);
    if (answer) Write<uint32_t>(answer, size);
    return kOk;
}
uint32_t TtyRead(int32_t, uint32_t, uint32_t, uint32_t answer)
{
    if (answer) Write<uint32_t>(answer, 0);
    return kOk;
}
uint32_t Access(uint32_t path, uint32_t) // is it there? (Everything that is may be read)
{
    const Place place = Locate(path);
    return !place.front.empty() && (place.itself || There(place.front) || OnlyBehind(place)) ? kOk : kNoSuchFile;
}
uint32_t FreeSize(uint32_t, uint32_t block, uint32_t blocks) // the disk is never full: 32 GiB free (as in libs/game.cpp)
{
    Write<uint32_t>(block, 4096);
    Write<uint64_t>(blocks, 8ull << 20);
    return kOk;
}

// ---- files in the background: a thread of ours does one after the other, and calls the program's function after each
struct Wish
{
    uint32_t id, about, function;
    bool write;
};
std::deque<Wish> s_wishes;
WaitList s_worker;
bool s_has_worker = false;
uint32_t s_next_wish = 1, s_wish_room = 0;
void Background(Ppu& c)
{
    for (;;)
    {
        while (s_wishes.empty()) Wait(s_worker, kNever);
        const Wish w = s_wishes.front();
        s_wishes.pop_front();
        uint32_t e = kBadAddress;
        uint64_t done = 0;
        if (Memory_Usable(w.about, 40)) // the file, 64 bits for where, the memory, 64 bits for how much, 64 of the program's own
        {
            const uint32_t file = Read<uint32_t>(w.about), memory = Read<uint32_t>(w.about + 16);
            const uint64_t size = Read<uint64_t>(w.about + 24);
            Write<uint64_t>(s_wish_room, 0);
            const Open* o = Get(file);
            const int64_t before = o ? Tell(o->file) : 0; // (the file's own place stays where it was)
            e = SeekFile(file, Read<int64_t>(w.about + 8), 0, 0);
            if (e == kOk) e = w.write ? WriteFile(file, memory, size, s_wish_room) : ReadFile(file, memory, size, s_wish_room);
            if ((o = Get(file))) Seek(o->file, before, SEEK_SET);
            done = Read<uint64_t>(s_wish_room);
        }
        if (w.function) CallProgram(c, w.function, { w.about, uint64_t(int64_t(int32_t(e))), w.id, done });
    }
}
uint32_t Wished(uint32_t about, uint32_t answer, uint32_t function, bool write)
{
    if (!Memory_Usable(about, 40)) return kBadAddress;
    if (!Get(Read<uint32_t>(about))) return kBadFile;
    if (!s_wish_room && !(s_wish_room = Memory_NewStack(0x10000))) return kNoMemory;
    if (!s_has_worker)
    {
        Thread* const t = NewThread(Read<uint32_t>(NativeDescriptor(Background)), 0, 0, 0, 0x10000, false, "files in the background");
        if (!t) return kNoMemory;
        t->ours = s_has_worker = true;
    }
    Write<uint32_t>(answer, s_next_wish);
    s_wishes.push_back({ s_next_wish++, about, function, write });
    if (!s_worker.empty()) Wake(*s_worker.front());
    return kOk;
}
uint32_t ReadLater(uint32_t about, uint32_t answer, uint32_t function) { return Wished(about, answer, function, false); }
uint32_t WriteLater(uint32_t about, uint32_t answer, uint32_t function) { return Wished(about, answer, function, true); }
uint32_t CancelLater(uint32_t id) // one that hasn't begun
{
    for (auto w = s_wishes.begin(); w != s_wishes.end(); ++w)
        if (w->id == id) return s_wishes.erase(w), kOk;
    return kInvalid;
}
uint32_t LaterStart(uint32_t) { return kOk; }

uint32_t OpenByLibrary(uint32_t path, uint32_t flags, uint32_t answer, uint32_t, uint64_t) { return OpenFile(path, flags, answer); }
} // namespace

bool Files_BeingSaved(uint64_t now)
{
    const auto lately = [&](uint64_t then) { return now < then + kStillSaving; };
    const auto done = [&](const fs::path& p) { // removed and written again; it only waits for its place
        const auto c = s_changes.find(p);
        return c != s_changes.end() && c->second.whole;
    };
    return std::any_of(s_open.begin(), s_open.end(), [&](const auto& o) { return o.second.writable && lately(o.second.written); }) ||
           std::any_of(s_removed.begin(), s_removed.end(), [&](const auto& r) { return lately(r.second.since) && !done(r.first); }) || (s_any_moved && lately(s_moved));
}
uint64_t s_stop_at = 0; // the console's time when Stop began: it runs on without its pace then
void Files_Tick(uint64_t now)
{
    if (Threads_Stopping() && !s_stop_at) s_stop_at = now;
    if ((s_changes.empty() && s_removed.empty()) || Threads_Stopping()) return; // (what is written while it is being stopped either gets finished or not)
    const SaveWriting writing; // (all that is due now, not only each file: platform/save_gate.h)
    std::vector<fs::path> due;
    for (const auto& [path, change] : s_changes)
    {
        const bool slow = change.over && !change.whole;
        if (change.failed || now < (slow ? change.written + kSlowSave : change.begun + kSettled)) continue;
        std::error_code e;
        if (slow && (fs::file_size(Beside(path), e) < change.old || e)) continue;
        due.push_back(path);
    }
    for (const fs::path& path : due)
    {
        std::error_code e;
        s_changes[path].begun = s_changes[path].written = now; // (if it can't be now, the next time)
        if (fs::file_size(Beside(path), e) > kNoSave || e || !PutInPlace(path, 0)) continue;
        for (auto& [number, o] : s_open)
            if (o.writable && SameFile(o.path, path)) o.kept = true;
    }
    due.clear();
    for (const auto& [path, how] : s_removed)
        if (now >= how.since + kSettled && !how.again) due.push_back(path);
    for (const fs::path& path : due) Settle(path);
}
void Files_End(bool by_itself, uint64_t now)
{
    const SaveWriting writing; // (all files of a save, not only each: platform/save_gate.h)
    constexpr int kAtTheEnd = 100; // ms for each file: Stop has little time left, and what can't be put in its place waits for the next start
    // What the program left open. If it was ended in the middle of writing, the old file is worth more than the piece of a new one
    const auto finished = [&](uint64_t then) { return by_itself || now >= then + kStillSaving; };
    // A removed file goes for good if the program ended by itself, or if it had been gone for a while when Stop began. Else the new one may
    // still have been to come
    const uint64_t stop = s_stop_at ? s_stop_at : now;
    const auto gone = [&](const Removed& r) { return !r.again && (by_itself || stop >= r.since + kSettled); };
    for (auto& [number, o] : s_open)
        if (!o.folder && o.file && std::fclose(o.file) != 0 && o.writable)
            if (const auto c = s_changes.find(o.path); c != s_changes.end()) c->second.failed = true;
    s_open.clear();
    const auto changes = s_changes;
    for (const auto& [path, change] : changes)
    {
        if (!change.failed && (change.whole || change.kept || (finished(change.written) && (by_itself || !change.over))))
        {
            // (if it can't be put in its place it keeps a name by which the next start finds it: LookFor)
            std::string why;
            if (!SaveFile_Commit(Beside(path), path, &why, { .keep = true, .wait_ms = kAtTheEnd }) && g_options.unsaved) g_options.unsaved(path, why);
            else if (s_kept.count(path)) SaveFile_Forget(path);
            s_kept.erase(path), s_removed.erase(path);
            continue;
        }
        ThrowAway(path);
        s_removed.erase(path); // (removed to be written anew, and that wasn't finished: the old one stays)
    }
    for (const fs::path& path : s_kept) // an earlier whole one, and nothing newer was finished
        if (const auto r = s_removed.find(path); r != s_removed.end() && gone(r->second)) continue; // (removed for good)
        else for (const SaveFileFound& f : SaveFile_Recover(path, kAtTheEnd))
            if (f.state == SaveFileFound::Waiting && g_options.unsaved) g_options.unsaved(path, "another program has it open. What the game saved last is used at the next start.");
    const auto removed = s_removed;
    for (const auto& [path, how] : removed)
        if (gone(how)) Settle(path);
    s_changes.clear(), s_removed.clear(), s_looked.clear(), s_kept.clear(), s_stop_at = 0;
}
void Files_Start()
{
    AddCalls({ { 402, LV2_CALL(TtyRead) }, { 403, LV2_CALL(TtyWrite) }, { 801, LV2_CALL(OpenFile) }, { 802, LV2_CALL(ReadFile) }, { 803, LV2_CALL(WriteFile) },
               { 804, LV2_CALL(Close) }, { 805, LV2_CALL(OpenFolder) }, { 806, LV2_CALL(ReadFolder) }, { 807, LV2_CALL(CloseFolder) }, { 808, LV2_CALL(Stat) },
               { 809, LV2_CALL(FStat) }, { 811, LV2_CALL(MakeFolder) }, { 812, LV2_CALL(Rename) }, { 813, LV2_CALL(RemoveFolder) }, { 814, LV2_CALL(RemoveFile) },
               { 818, LV2_CALL(SeekFile) }, { 820, LV2_CALL(Flush) }, { 834, LV2_CALL(Chmod) } });
    AddLibrary({ { "sys_fs", 0x718BF5F8, LV2_CALL(OpenByLibrary) }, { "sys_fs", 0x2CB51F0D, LV2_CALL(Close) }, { "sys_fs", 0x4D5FF8E2, LV2_CALL(ReadFile) },
                 { "sys_fs", 0xECDCF2AB, LV2_CALL(WriteFile) }, { "sys_fs", 0xA397D042, LV2_CALL(SeekFile) }, { "sys_fs", 0x7DE6DCED, LV2_CALL(Stat) },
                 { "sys_fs", 0xEF3EFA34, LV2_CALL(FStat) }, { "sys_fs", 0x99406D0B, LV2_CALL(Chmod) }, { "sys_fs", 0xBA901FE6, LV2_CALL(MakeFolder) },
                 { "sys_fs", 0x2796FDF3, LV2_CALL(RemoveFolder) }, { "sys_fs", 0x7F4677A8, LV2_CALL(RemoveFile) }, { "sys_fs", 0x3F61245C, LV2_CALL(OpenFolder) },
                 { "sys_fs", 0xFF42DCC3, LV2_CALL(CloseFolder) }, { "sys_fs", 0x5C74903D, LV2_CALL(ReadFolder) },
                 { "sys_fs", 0x06E681ED, LV2_CALL(Access) }, { "sys_fs", 0xAA3B4BCD, LV2_CALL(FreeSize) }, { "sys_fs", 0xDB869F20, LV2_CALL(LaterStart) },
                 { "sys_fs", 0x9F951810, LV2_CALL(LaterStart) }, { "sys_fs", 0xC1C507E7, LV2_CALL(ReadLater) }, { "sys_fs", 0x4CEF342E, LV2_CALL(WriteLater) },
                 { "sys_fs", 0x7F13FC8C, LV2_CALL(CancelLater) } });
}
} // namespace ps3::lv2
