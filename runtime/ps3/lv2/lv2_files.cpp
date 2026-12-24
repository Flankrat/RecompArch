// SPDX-License-Identifier: GPL-3.0-or-later
// Files: the console's folders (Options::folders) are folders on the PC. A program can't leave them.
// Reading takes a fixed guest time, however slow the PC's disk is, and the data is there only afterwards.
#include "lv2.h"

#include "../../platform/utf8_path.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <thread>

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
    // A file that is written anew lies beside the old one until it is closed: a program that is ended in the middle of saving,
    // or a PC's program that is, leaves the old save whole
    bool beside = false, failed = false; // failed: something couldn't be written
    uint64_t written = 0;                // when last, or when it was opened
    // a folder instead: what is in it, read when it was opened
    bool folder = false;
    std::vector<std::pair<std::string, uint8_t>> names;
    size_t next = 0;
};
std::map<uint32_t, Open> s_open;
constexpr uint32_t kFirst = 3, kMost = 255; // 0 to 2 belong to the console output
constexpr uint64_t kStillSaving = kUnitsPerSecond; // a file open for writing that nothing was written to for so long: the program just keeps it open

const char* const kBeside = ".recomparch-new";
fs::path Beside(fs::path p) { return p += kBeside; }
bool IsBeside(const std::string& name) { return name.ends_with(kBeside); }
bool SameFile(const fs::path& a, const fs::path& b)
{
#ifdef _WIN32
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
#else
    return a == b;
#endif
}
bool IsOpen(const fs::path& p)
{
    return std::any_of(s_open.begin(), s_open.end(), [&](const auto& o) { return !o.second.folder && SameFile(o.second.path, p); });
}
bool BeingMade(const fs::path& p) // its new contents lie beside it
{
    return std::any_of(s_open.begin(), s_open.end(), [&](const auto& o) { return o.second.beside && SameFile(o.second.path, p); });
}
fs::path Real(const fs::path& p) { return BeingMade(p) ? Beside(p) : p; } // where a file's contents are now
std::FILE* OpenStream(const fs::path& p, const char* mode)
{
#ifdef _WIN32
    return _wfopen(p.c_str(), std::wstring(mode, mode + std::strlen(mode)).c_str());
#else
    return std::fopen(p.c_str(), mode);
#endif
}
// The new file takes the old one's place
bool Replace(const fs::path& p)
{
    std::error_code e;
    for (int tries = 0; tries < 10; tries++) // (on Windows something may be looking at the old one just now)
    {
        fs::rename(Beside(p), p, e);
        if (!e) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    Log("a file couldn't be put in its place: " + PathShown(p) + " (" + e.message() + "). It lies beside it, as " + PathShown(Beside(p).filename()));
    return false;
}

// The PC's path for a console one; empty: it leads nowhere. ".." never gets above the console folder.
fs::path OnThePc(const std::string& path, bool& folder_itself)
{
    folder_itself = false;
    std::vector<std::string> parts;
    for (size_t at = 0; at < path.size();)
    {
        const size_t end = std::min(path.find('/', at), path.size());
        const std::string part = path.substr(at, end - at);
        at = end + 1;
        if (part.empty() || part == ".") continue;
        if (part == "..")
        {
            if (parts.empty()) return {};
            parts.pop_back();
            continue;
        }
        // what a PC would take for something else: a drive, another folder, a stream
        if (part.find_first_of("\\:") != std::string::npos || part.find('\0') != std::string::npos) return {};
        parts.push_back(part);
    }
    const std::pair<std::string, fs::path>* best = nullptr;
    size_t best_parts = 0;
    for (const auto& f : g_options.folders)
    {
        std::vector<std::string> root;
        for (size_t at = 0; at < f.first.size();)
        {
            const size_t end = std::min(f.first.find('/', at), f.first.size());
            if (end > at) root.push_back(f.first.substr(at, end - at));
            at = end + 1;
        }
        if (root.size() <= parts.size() && std::equal(root.begin(), root.end(), parts.begin()) && (!best || root.size() > best_parts))
        {
            best = &f;
            best_parts = root.size();
        }
    }
    if (!best) return {};
    fs::path p = best->second;
    for (size_t k = best_parts; k < parts.size(); k++) p /= PathFromUtf8(parts[k]);
    folder_itself = best_parts == parts.size();
    return p;
}
fs::path Path(uint32_t address, bool* folder_itself = nullptr)
{
    bool itself;
    const fs::path p = OnThePc(ReadText(address), itself);
    if (folder_itself) *folder_itself = itself;
    return p;
}

} // namespace

fs::path Files_OnThePc(const std::string& console_path)
{
    bool itself;
    return OnThePc(console_path, itself);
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

uint32_t NewNumber()
{
    for (uint32_t k = kFirst; k <= kMost; k++)
        if (!s_open.count(k)) return k;
    return 0;
}

uint32_t OpenFile(uint32_t path, uint32_t flags, uint32_t answer)
{
    bool itself;
    const fs::path p = Path(path, &itself);
    if (p.empty()) return kNoSuchFile;
    const uint32_t access = flags & kAccess;
    if (access == kAccess) return kInvalid;
    std::error_code e;
    const bool made = BeingMade(p), exists = made || fs::exists(p, e);
    if (itself || (exists && fs::is_directory(p, e))) return kIsFolder;
    if (exists && (flags & kCreate) && (flags & kExclusive)) return kExists;
    if (!exists && !(flags & kCreate)) return kNoSuchFile;
    const uint32_t number = NewNumber();
    if (!number) return kTooManyOpen;
    Open o;
    o.readable = access != kWriteOnly;
    o.writable = access != 0;
    o.append = flags & kAppend;
    o.path = p;
    // opened for both, so that one stream serves; what the program may do is checked here
    const bool fresh = !exists || ((flags & kTruncate) && o.writable);
    const char* const mode = fresh ? "w+b" : o.writable ? "r+b" : "rb";
    o.written = Now();
    o.beside = made;
    if (fresh && o.writable && !made && !IsOpen(p))
    {
        // (the old one has to be one that may be written: replacing it asks nobody)
        std::FILE* const old = exists ? OpenStream(p, "r+b") : nullptr;
        if (exists && !old) return kNoAccess;
        if (old) std::fclose(old);
        o.file = OpenStream(Beside(p), mode);
        o.beside = o.file != nullptr;
    }
    if (!o.file) o.file = OpenStream(made ? Beside(p) : p, mode);
    if (!o.file) return fs::exists(p.parent_path(), e) ? kNoAccess : kNoSuchFile;
    s_open[number] = std::move(o);
    Write<uint32_t>(answer, number);
    DiskTime(0);
    return kOk;
}
Open* Get(uint32_t number, bool folder = false)
{
    const auto o = s_open.find(number);
    return o == s_open.end() || o->second.folder != folder ? nullptr : &o->second;
}
uint32_t Close(uint32_t number)
{
    Open* const o = Get(number);
    if (!o) return kBadFile;
    const Open was = *o;
    bool ok = std::fclose(was.file) == 0 && !was.failed;
    s_open.erase(number);
    if (was.beside && !BeingMade(was.path))
    {
        std::error_code e;
        if (ok) ok = Replace(was.path);
        else fs::remove(Beside(was.path), e); // (the program is told; the old one stays)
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
    Seek(o->file, 0, o->append ? SEEK_END : SEEK_CUR); // (C wants this between reading and writing)
    const size_t put = std::fwrite(g_memory + from, 1, size_t(size), o->file);
    o->written = Now();
    if (std::fflush(o->file) != 0 || put != size) return o->failed = true, kIoError;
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
    return p.empty() ? kNoSuchFile : Describe(Real(p), at);
}
uint32_t FStat(uint32_t number, uint32_t at)
{
    const Open* const o = Get(number);
    if (!o) return kBadFile;
    std::fflush(o->file);
    return Describe(o->beside ? Beside(o->path) : o->path, at);
}
uint32_t Chmod(uint32_t path, uint32_t)
{
    std::error_code e;
    const fs::path p = Path(path);
    return !p.empty() && fs::exists(Real(p), e) ? kOk : kNoSuchFile;
}
uint32_t MakeFolder(uint32_t path, uint32_t)
{
    bool itself;
    const fs::path p = Path(path, &itself);
    if (p.empty()) return kNoSuchFile;
    std::error_code e;
    if (itself || fs::exists(Real(p), e)) return kExists;
    if (fs::create_directory(p, e)) return kOk;
    return ErrorOf(e);
}
uint32_t RemoveFolder(uint32_t path)
{
    bool itself;
    const fs::path p = Path(path, &itself);
    std::error_code e;
    if (p.empty() || !fs::exists(p, e)) return kNoSuchFile;
    if (itself) return kNotAllowed;
    if (!fs::is_directory(p, e)) return kNotAFolder;
    std::vector<fs::path> left; // by a program that was ended while it saved: nothing the console knows of
    for (const auto& entry : fs::directory_iterator(p, e))
    {
        const std::string name = PathToUtf8(entry.path().filename());
        if (!IsBeside(name) || BeingMade(p / PathFromUtf8(name.substr(0, name.size() - std::strlen(kBeside))))) return kNotEmpty;
        left.push_back(entry.path());
    }
    for (const fs::path& f : left) fs::remove(f, e);
    return fs::remove(p, e) ? kOk : ErrorOf(e);
}
uint32_t RemoveFile(uint32_t path)
{
    const fs::path p = Path(path);
    std::error_code e;
    if (p.empty() || !fs::exists(Real(p), e)) return kNoSuchFile;
    if (fs::is_directory(p, e)) return kIsFolder;
    if (IsOpen(p)) return kBusy; // (Windows can't, so nobody can)
    return fs::remove(p, e) ? kOk : ErrorOf(e);
}
uint32_t Rename(uint32_t from, uint32_t to)
{
    bool a_itself, b_itself;
    const fs::path a = Path(from, &a_itself), b = Path(to, &b_itself);
    std::error_code e;
    if (a.empty() || b.empty() || !fs::exists(Real(a), e)) return kNoSuchFile;
    if (a_itself || b_itself) return kNotAllowed;
    if (fs::exists(Real(b), e)) return kExists;
    for (const auto& [number, o] : s_open) // the file itself, or one somewhere in the folder (Windows can't, so nobody can)
        if (!o.folder && std::mismatch(a.begin(), a.end(), o.path.begin(), o.path.end()).first == a.end()) return kBusy;
    fs::rename(a, b, e);
    return e ? ErrorOf(e) : kOk;
}

uint32_t OpenFolder(uint32_t path, uint32_t answer)
{
    const fs::path p = Path(path);
    std::error_code e;
    if (p.empty() || !fs::exists(p, e)) return kNoSuchFile;
    if (!fs::is_directory(p, e)) return kNotAFolder;
    const uint32_t number = NewNumber();
    if (!number) return kTooManyOpen;
    Open o;
    o.folder = true;
    o.path = p;
    for (const auto& entry : fs::directory_iterator(p, e))
        if (const std::string name = PathToUtf8(entry.path().filename()); !IsBeside(name)) o.names.emplace_back(name, uint8_t(entry.is_directory() ? 1 : 2));
    for (const auto& [n, f] : s_open) // new ones that lie only beside their place yet
        if (f.beside && SameFile(f.path.parent_path(), p) && !fs::exists(f.path, e))
            if (const std::pair<std::string, uint8_t> name{ PathToUtf8(f.path.filename()), 2 }; !std::count(o.names.begin(), o.names.end(), name)) o.names.push_back(name);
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
uint32_t OpenByLibrary(uint32_t path, uint32_t flags, uint32_t answer, uint32_t, uint64_t) { return OpenFile(path, flags, answer); }
} // namespace

bool Files_BeingSaved(uint64_t now)
{
    return std::any_of(s_open.begin(), s_open.end(), [&](const auto& o) { return o.second.writable && now >= o.second.written && now - o.second.written < kStillSaving; });
}
void Files_End(bool by_itself, uint64_t now)
{
    // What the program left open. If it was ended in the middle of writing, the old file is worth more than the piece of a new one
    std::map<fs::path, bool> whole;
    for (auto& [number, o] : s_open)
    {
        if (o.folder) continue;
        const bool closed = std::fclose(o.file) == 0 && !o.failed;
        std::error_code e;
        if (!o.beside) continue;
        const bool good = closed && (by_itself || now - std::min(now, o.written) >= kStillSaving || !fs::exists(o.path, e));
        const auto known = whole.try_emplace(o.path, good).first;
        known->second = known->second && good;
    }
    s_open.clear();
    for (const auto& [path, good] : whole)
    {
        std::error_code e;
        if (good) Replace(path);
        else fs::remove(Beside(path), e);
    }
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
                 { "sys_fs", 0xFF42DCC3, LV2_CALL(CloseFolder) }, { "sys_fs", 0x5C74903D, LV2_CALL(ReadFolder) } });
}
} // namespace ps3::lv2
