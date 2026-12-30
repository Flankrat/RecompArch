// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_files.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <set>
#include <system_error>
#include <utility>
#ifndef _WIN32
#include <sys/resource.h>
#endif

#include "../install/file_names.h"
#include "../platform/utf8_path.h"
#include "cafe_unfinished.h"
#include "../platform/save_gate.h"
#include "common/PPCCallback.h"
#include "coreinit/coreinit_FS.h"
#include "coreinit/coreinit_Memory.h"
#include "coreinit/coreinit_Thread.h"

namespace fs = std::filesystem;

namespace cafe
{
namespace
{
using Request = iosu::fsa::FSAShimBuffer;
using Operation = FSA_CMD_OPERATION_TYPE;

constexpr uint64 kEachRequest = Espresso::CORE_CLOCK / 10000;    // 0.1 ms and
constexpr uint64 kCyclesPerByte = 12;                            // about 100 MB a second
constexpr size_t kMostClients = 624, kMostHandles = 0x3C0;       // (Cemu's iosu_fsa.cpp)
constexpr uint64 kFreeSpace = 30ull * 1024 * 1024 * 1024;

struct OpenFile
{
    FILE* file = nullptr;
    bool canWrite = false, appends = false;
    bool emptied = false, changed = false;      // opened as a new file; written to since it was last whole
    bool failed = false;                        // not all of it could be written
    bool unplaced = false;                      // written to since its content last took the save's place (cafe_unfinished.h)
    std::chrono::steady_clock::time_point first{}, wrote{};      // when that was for the first time (without a longer rest since), and last; the game's time
    uint64 position = 0;
    std::vector<fs::path> entries;              // of a folder; position counts them
    bool isFolder = false;
    fs::path path, content;                     // what the game calls it; where that is on the PC now (cafe_unfinished.h)
    uint16 check = 0;                           // tells a handle from an older one with the same place
    bool used = false;
};
struct Client { std::string folder = "/"; bool used = false; };

struct Answer { MPTR callback; MEMPTR<void> context; sint32 result; };

std::string s_content, s_save, s_card;
std::string s_console;               // what lies in the console's own storage: replacements of ours (data/wiiu)
std::string s_memory;                 // the console's storage as far as it is the player's own
bool s_toldContent = false;          // that the program asks for files that didn't come with it
std::vector<OpenFile> s_open(kMostHandles);     // these three: only the thread that does the work
uint16 s_nextCheck = 1;
std::vector<Client> s_clients(kMostClients);
std::deque<Answer> s_answers;                   // under the scheduler lock
bool s_toldFailure = false;                     // (once a game is enough)
CafeStaticVar<OSThread_t> s_thread{coreinit::g_coreinitStaticData};
CafeStaticVar<uint8, 128 * 1024> s_stack{coreinit::g_coreinitStaticData};
CafeStaticVar<coreinit::OSSemaphore> s_answered{coreinit::g_coreinitStaticData};

bool SeekTo(FILE* file, uint64 position)
{
#ifdef _WIN32
    return _fseeki64(file, (long long)position, SEEK_SET) == 0;
#else
    return fseeko(file, (off_t)position, SEEK_SET) == 0;
#endif
}
// The name of something in a PC folder; "" for one with no UTF-8 form (Windows allows half a character in a
// name, and the conversion throws for it): no name a game can ask for.
std::string NameOf(const fs::path& path)
{
    try { return PathToUtf8(path.filename()); }
    catch (const std::system_error&) { return {}; }
}
uint64 SizeOf(const fs::path& path) { std::error_code e; const auto n = fs::file_size(path, e); return e ? 0 : n; }

std::string Lower(std::string text)
{
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return text;
}
// The parts of a path, absolute or from the client's folder, "." and ".." worked out
std::vector<std::string> Parts(const Client& client, const char* path)
{
    std::vector<std::string> parts;
    const auto add = [&](std::string_view text) {
        while (!text.empty())
        {
            const size_t end = std::min(text.find('/'), text.size());
            const std::string_view part = text.substr(0, end);
            if (part == "..") { if (!parts.empty()) parts.pop_back(); }
            else if (!part.empty() && part != ".") parts.emplace_back(part);
            text.remove_prefix(std::min(end + 1, text.size()));
        }
    };
    if (*path != '/') add(client.folder);
    add(path);
    return parts;
}
// One name of a path as a name on this PC; empty (the game is told "not found") for one that
//  - could lead out of the folder, or is a device on Windows: what is written to "nul" is gone
//    (install/file_names.h);
//  - ends in a dot or a space on Windows, which drops those: "a." would be "a", and "..." the folder itself;
//  - isn't UTF-8 (Shift-JIS, say) on Windows, whose conversion throws for it, and on macOS, whose disks
//    refuse it.
// Elsewhere the last two are names like any other.
fs::path NameOnPc(const std::string& name)
{
    if (!FileName_IsPlain(name)) return {};
#ifdef _WIN32
    if (name.back() == '.' || name.back() == ' ') return {};
#elif defined(__APPLE__)
    if (!Utf8_IsValid(name)) return {};
#endif
    try { return PathFromUtf8(name); }
    catch (const std::system_error&) { return {}; }
}
struct Place { fs::path path; bool found = false, writable = false, noHandles = false; };
// The path's names from the third on, in that folder
Place LocateIn(const fs::path& folder, const std::vector<std::string>& parts)
{
    Place place;
    place.path = folder;
    std::error_code e;
    bool exists = fs::exists(place.path, e);
    for (size_t i = 2; i < parts.size(); i++)
    {
        const fs::path name = NameOnPc(parts[i]);
        if (name.empty()) return {};
        fs::path next = place.path / name;
        // (what the game removed may still be on the PC, and what it is making is somewhere else: cafe_unfinished.h)
        if (exists && !(fs::exists(next, e) && !unfinished::IsGone(next)) && !unfinished::IsBeingMade(next))
        {
            exists = false;
            const std::string wanted = Lower(parts[i]);
            for (const auto& entry : fs::directory_iterator(place.path, e))
                if (Lower(NameOf(entry.path())) == wanted && !unfinished::IsGone(entry.path()) && !unfinished::IsOurs(entry.path())) { next = entry.path(); exists = true; break; }
            // (the PC has no handle left to look into the folder: that says nothing about the file)
            if (e == std::errc::too_many_files_open || e == std::errc::too_many_files_open_in_system) place.noHandles = true;
        }
        place.path = std::move(next);
    }
    place.found = exists;
    return place;
}
// Where that is on the PC. path: with the names' real spelling as far as they exist.
Place Locate(const std::vector<std::string>& parts)
{
    Place place;
    if (parts.size() < 2 || parts[0] != "vol") return place;
    // The console's own storage. What titles share there (saves) is the player's, in the folder `memory`; what lies in it of
    // the system's files (sys) comes before ours, so players can use those of their own console
    if (parts[1] == "storage_mlc01" && parts.size() > 2 && !s_memory.empty())
    {
        const Place own = LocateIn(PathFromUtf8(s_memory), parts);
        const bool saves = parts[2] == "usr";
        if (saves || own.found) return { own.path, own.found, saves, own.noHandles };
    }
    const std::string* const folder = parts[1] == "content" ? &s_content : parts[1] == "save" ? &s_save :
                                      parts[1] == "external01" ? &s_card : parts[1] == "storage_mlc01" ? &s_console : nullptr;
    if (folder == &s_content && folder->empty() && parts.size() > 2 && !std::exchange(s_toldContent, true))
        TellPlayer("Files of this program are missing", "It asks for files of its content folder (" + parts[2] + "), but only the program itself (.rpx) is here. "
                   "Programs that need that folder can't be installed yet, so this one may stop or show less than it should.");
    if (!folder || folder->empty()) return place;
    place = LocateIn(PathFromUtf8(*folder), parts);
    place.writable = !place.path.empty() && (folder == &s_save || folder == &s_card);
    return place;
}

OpenFile* FromHandle(uint32 handle, bool folder)
{
    const uint32 index = handle >> 16;
    if (index >= s_open.size()) return nullptr;
    OpenFile& open = s_open[index];
    return open.used && open.check == (uint16)handle && open.isFolder == folder ? &open : nullptr;
}
OpenFile* NewHandle(uint32& handle)
{
    for (size_t i = 0; i < s_open.size(); i++)
        if (!s_open[i].used)
        {
            s_open[i] = {};
            s_open[i].used = true;
            s_open[i].check = s_nextCheck++;
            handle = (uint32)i << 16 | s_open[i].check;
            return &s_open[i];
        }
    return nullptr;
}
FSA_RESULT FromSystem(const std::error_code& e)
{
    if (!e) return FSA_RESULT::OK;
    if (e == std::errc::no_such_file_or_directory) return FSA_RESULT::NOT_FOUND;
    if (e == std::errc::file_exists || e == std::errc::directory_not_empty) return FSA_RESULT::ALREADY_EXISTS;
    if (e == std::errc::no_space_on_device) return FSA_RESULT::STORAGE_FULL;
    if (e == std::errc::too_many_files_open || e == std::errc::too_many_files_open_in_system) return FSA_RESULT::MAX_FILES;
    return FSA_RESULT::PERMISSION_ERROR;
}
bool SamePath(const fs::path& a, const fs::path& b) { return unfinished::Within(a, b) && unfinished::Within(b, a); }
bool IsOpenAs(const fs::path& path, bool changedOnly)
{
    return std::any_of(s_open.begin(), s_open.end(), [&](const OpenFile& other) { return other.used && !other.isFolder && (!changedOnly || other.changed) && SamePath(other.path, path); });
}
// The content of a file that is still open takes the save's place: a copy of it does
void PutInPlace(const fs::path& path)
{
    for (OpenFile& other : s_open)
        if (other.used && other.file && other.unplaced && SamePath(other.path, path))
        {
            if (fflush(other.file)) other.failed = true;
            other.unplaced = false;
        }
    const bool placed = unfinished::Finish(path, true);
    for (OpenFile& other : s_open)
        if (other.used && other.changed && SamePath(other.path, path)) (placed ? other.emptied : other.unplaced) = !placed;
}
// A file that a game changes and keeps open takes its place too, but not in the middle of a save: when it has rested for a
// moment, or, if it never rests, some seconds after the first write. One that is written anew is half until it is closed;
// but a game may never close it. So it counts as one that stays open after a much longer time, above all when there is an
// older one; and never while it is shorter than that, as long as it is written to, or once the player ends the game.
constexpr std::chrono::milliseconds kRest{ 1000 }, kNoRest{ 5000 }, kRestAnew{ 8000 }, kNoRestAnew{ 30000 };
std::chrono::milliseconds RestOverOld()
{
#ifdef CAFE_CHECKS
    if (const char* given = std::getenv("RECOMP_TEST_REST_OVER_OLD")) return std::chrono::milliseconds(std::atoi(given));
#endif
    return std::chrono::seconds(30);
}
void PlaceOpenOnes()
{
    const auto now = unfinished::Now();
    for (const OpenFile& open : s_open)
        if (open.used && open.unplaced && !open.failed && unfinished::Due(open.path, std::chrono::seconds(1)))      // (that long after it couldn't, too)
        {
            auto first = open.first, last = open.wrote;
            bool anew = false;
            for (const OpenFile& other : s_open)
                if (other.used && other.unplaced && SamePath(other.path, open.path))
                {
                    first = std::min(first, other.first);
                    last = std::max(last, other.wrote);
                    anew |= other.emptied;
                }
            std::error_code e;
            const bool overOld = anew && fs::exists(open.path, e) && !unfinished::IsGone(open.path);
            if (overOld)
            {
                if (now - last < RestOverOld() || unfinished::IsStopping() || SizeOf(open.content) < SizeOf(open.path)) continue;
            }
            else if (now - last < (anew ? kRestAnew : kRest) && now - first < (anew ? kNoRestAnew : kNoRest)) continue;
            PutInPlace(open.path);
        }
}
void Wrote(OpenFile& open)
{
    const auto now = unfinished::Now();
    if (!open.unplaced || now - open.wrote >= kNoRest) open.first = now;
    open.unplaced = true;
    open.wrote = now;
}
void Tidy()
{
    const SaveWriting writing;   // (all that is due now, not only each file: platform/save_gate.h)
    PlaceOpenOnes();
    unfinished::Settle();
    if (const std::string trouble = unfinished::Trouble(); !trouble.empty()) TellPlayer("A save could not be put in its place yet", trouble);
}
void WriteFailed(OpenFile* open)
{
    // (the file is not whole now, whichever of its handles is closed last)
    if (open)
        for (OpenFile& other : s_open)
            if (other.used && !other.isFolder && SamePath(other.path, open->path)) other.failed = true;
    if (s_toldFailure) return;
    s_toldFailure = true;
    TellPlayer("The game could not save", "The disk may be full, or RecompArch may not write to the folder of saves (" + s_save + ").");
}
// Before a file changes (cafe_unfinished.h). Not OK: it can't be kept as it is now, so it must not change.
FSA_RESULT Changing(OpenFile& open)
{
    unfinished::Changed();
    if (open.changed) return FSA_RESULT::OK;
    const FSA_RESULT result = FromSystem(unfinished::Write(open.path, open.emptied));
    open.changed = result == FSA_RESULT::OK;
    if (!open.changed)
    {
        // (a folder that isn't there is the game's own affair, unless it is the folder of saves)
        std::error_code e;
        if (result != FSA_RESULT::MAX_FILES && (result != FSA_RESULT::NOT_FOUND || !fs::exists(PathFromUtf8(s_save), e))) WriteFailed(nullptr);
        return result;
    }
    // every handle of the file goes on in the content that changes, also one that only reads
    const fs::path content = unfinished::Content(open.path);
    for (OpenFile& other : s_open)
        if (other.used && other.file && !SamePath(other.content, content) && SamePath(other.path, open.path))
        {
            FILE* const file = unfinished::OpenFile(content, other.canWrite ? "r+b" : "rb");
            if (!file) return FSA_RESULT::MAX_FILES;
            fclose(other.file);
            other.file = file;
            other.content = content;
        }
    return FSA_RESULT::OK;
}
// A file of the game's is open there, or within that folder
bool IsOpen(const fs::path& path)
{
    return std::any_of(s_open.begin(), s_open.end(), [&](const OpenFile& open) { return open.used && !open.isFolder && unfinished::Within(open.path, path); });
}
void Close(OpenFile& open)
{
    if (open.file) fclose(open.file);
    open = {};
}
// Closes a file, and what it became takes the save's place if nobody else has it open
void CloseFile(OpenFile& open)
{
    const fs::path path = open.path;
    const bool changed = open.changed, failed = open.failed;
    Close(open);
    if (!unfinished::IsBeingMade(path)) return;
    if (changed) unfinished::Changed();
    if (!IsOpenAs(path, false))
    {
        if (failed) unfinished::Drop(path);
        else unfinished::Finish(path, false);
    }
    else if (changed && !failed && !IsOpenAs(path, true)) PutInPlace(path);
}
void Describe(const fs::path& path, FSStat_t& stat)
{
    memset(&stat, 0, sizeof stat);
    std::error_code e;
    // (a folder has no size: Hyrule Warriors reads one that has as a file, says Cemu)
    const bool folder = fs::is_directory(path, e);
    stat.flag = folder ? FSFlag::IS_DIR : FSFlag::IS_FILE;
    stat.size = folder ? 0 : (uint32)SizeOf(unfinished::Content(path));
    stat.permissions = 0x777;
}

FSA_RESULT Open(const Client& client, Request& r)
{
    auto& response = r.response.cmdOpenFile.fileHandleOutput;
    response = (uint32)FS_INVALID_HANDLE_VALUE;
    std::string mode((const char*)r.request.cmdOpenFile.mode);
    std::erase(mode, 'b');
    static const std::set<std::string> known = { "r", "r+", "w", "w+", "a", "a+" };
    if (!known.contains(mode)) return FSA_RESULT::INVALID_PARAM;
    const Place place = Locate(Parts(client, (const char*)r.request.cmdOpenFile.path));
    if (place.noHandles) return FSA_RESULT::MAX_FILES;
    if (place.path.empty() || (!place.found && mode[0] == 'r')) return FSA_RESULT::NOT_FOUND;
    std::error_code e;
    if (place.found && fs::is_directory(place.path, e)) return FSA_RESULT::NOT_FILE;
    const bool writes = mode != "r";
    if (writes && !place.writable) return FSA_RESULT::PERMISSION_ERROR;
    // ("a": opened like "r+" and written at its end, since a PC's "a" mode allows no reading back)
    // (the handle first: opening for "w" empties the file, and an answer that says no must leave it as it is)
    uint32 handle;
    OpenFile* open = NewHandle(handle);
    if (!open) return FSA_RESULT::MAX_FILES;
    open->canWrite = writes;
    open->path = place.path;
    open->emptied = mode[0] == 'w' || !place.found;
    if (writes && open->emptied)
        if (const FSA_RESULT result = Changing(*open); result != FSA_RESULT::OK)
        {
            Close(*open);
            return result;
        }
    open->content = unfinished::Content(place.path);
    open->file = unfinished::OpenFile(open->content, mode[0] == 'w' ? "w+b" : !writes ? "rb" : place.found ? "r+b" : "w+b");
    if (!open->file)
    {
        const int why = errno;
        const bool tooMany = why == EMFILE || why == ENFILE;     // (the PC's limit, not the console's)
        const fs::path path = open->path;
        Close(*open);
        if (writes && !IsOpenAs(path, false)) unfinished::Drop(path);
        // (a folder that isn't there is the game's own affair, unless it is the folder of saves)
        if (writes && !tooMany && (why != ENOENT || !fs::exists(PathFromUtf8(s_save), e))) WriteFailed(nullptr);
        return tooMany ? FSA_RESULT::MAX_FILES : FSA_RESULT::NOT_FOUND;
    }
    open->appends = mode[0] == 'a';
    response = handle;
    return FSA_RESULT::OK;
}
FSA_RESULT OpenFolder(const Client& client, Request& r)
{
    r.response.cmdOpenDir.dirHandleOutput = (uint32)FS_INVALID_HANDLE_VALUE;
    const Place place = Locate(Parts(client, (const char*)r.request.cmdOpenDir.path));
    std::error_code e;
    if (place.noHandles) return FSA_RESULT::MAX_DIRS;
    if (!place.found) return FSA_RESULT::NOT_FOUND;
    if (!fs::is_directory(place.path, e)) return FSA_RESULT::NOT_DIR;
    uint32 handle;
    OpenFile* open = NewHandle(handle);
    if (!open) return FSA_RESULT::MAX_DIRS;
    open->isFolder = true;
    for (const auto& entry : fs::directory_iterator(place.path, e))
        if (!unfinished::IsGone(entry.path()) && !unfinished::IsOurs(entry.path())) open->entries.push_back(entry.path());
    unfinished::AddNew(place.path, open->entries);
    // (in the order of their names: the PC's own order differs from one to the next)
    std::sort(open->entries.begin(), open->entries.end(), [](const auto& a, const auto& b) { return NameOf(a) < NameOf(b); });
    r.response.cmdOpenDir.dirHandleOutput = handle;
    return FSA_RESULT::OK;
}
FSA_RESULT ReadFolder(Request& r)
{
    OpenFile* open = FromHandle(r.request.cmdReadDir.dirHandle, true);
    if (!open) return FSA_RESULT::INVALID_DIR_HANDLE;
    while (open->position < open->entries.size())
    {
        const fs::path& path = open->entries[(size_t)open->position++];
        const std::string name = NameOf(path);
        FSDirEntry_t& entry = r.response.cmdReadDir.dirEntry;
        if (name.empty() || name.size() >= sizeof entry.name) continue;      // (longer than a name on the console can be)
        Describe(path, entry.stat);
        memset(entry.name, 0, sizeof entry.name);
        memcpy(entry.name, name.data(), name.size());
        return FSA_RESULT::OK;
    }
    return FSA_RESULT::END_OF_DIRECTORY;
}
FSA_RESULT Rename(const Client& client, Request& r)
{
    const std::vector<std::string> fromParts = Parts(client, (const char*)r.request.cmdRename.srcPath);
    const std::vector<std::string> toParts = Parts(client, (const char*)r.request.cmdRename.dstPath);
    const Place from = Locate(fromParts), to = Locate(toParts);
    if (!from.found || to.path.empty()) return FSA_RESULT::NOT_FOUND;
    // (/vol/save and the card themselves stay where they are)
    if (!from.writable || !to.writable || fromParts.size() < 3 || toParts.size() < 3) return FSA_RESULT::PERMISSION_ERROR;
    // (one that is open, or a folder with an open file in it, on either side: Windows refuses that too, and Linux
    // would let a handle go on writing where the old name's copy no longer fits)
    if (IsOpen(from.path) || IsOpen(to.path)) return FSA_RESULT::PERMISSION_ERROR;
    unfinished::Changed();
    return FromSystem(unfinished::Rename(from.path, to.path));
}

// Everything but reading and writing. Runs on the host thread that does the work, one after the other.
FSA_RESULT Do(Request& r, Client& client)
{
    std::error_code e;
    const auto file = [&](uint32 handle) { return FromHandle(handle, false); };
    switch ((Operation)(uint32)r.operationType)
    {
    case Operation::OPENFILE: return Open(client, r);
    case Operation::CLOSEFILE:
    {
        OpenFile* open = file(r.request.cmdCloseFile.fileHandle);
        if (!open) return FSA_RESULT::INVALID_FILE_HANDLE;
        const bool written = !open->canWrite || !fflush(open->file);
        if (!written) WriteFailed(open);
        CloseFile(*open);
        return written ? FSA_RESULT::OK : FSA_RESULT::FATAL_ERROR;
    }
    case Operation::FLUSHFILE:
    {
        OpenFile* open = file(r.request.cmdFlushFile.fileHandle);
        if (!open) return FSA_RESULT::INVALID_FILE_HANDLE;
        if (fflush(open->file)) { WriteFailed(open); return FSA_RESULT::FATAL_ERROR; }
        // (that isn't the end of a save: many games flush after each piece. PlaceOpenOnes does the rest)
        return FSA_RESULT::OK;
    }
    case Operation::SETPOS:
    {
        OpenFile* open = file(r.request.cmdSetPosFile.fileHandle);
        if (!open) return FSA_RESULT::INVALID_FILE_HANDLE;
        open->position = r.request.cmdSetPosFile.filePos;
        return FSA_RESULT::OK;
    }
    case Operation::GETPOS:
    {
        OpenFile* open = file(r.request.cmdGetPosFile.fileHandle);
        if (!open) return FSA_RESULT::INVALID_FILE_HANDLE;
        r.response.cmdGetPosFile.filePos = (uint32)open->position;
        return FSA_RESULT::OK;
    }
    case Operation::ISEOF:
    {
        OpenFile* open = file(r.request.cmdIsEof.fileHandle);
        if (!open) return FSA_RESULT::INVALID_FILE_HANDLE;
        fflush(open->file);
        return open->position >= SizeOf(open->content) ? FSA_RESULT::END_OF_FILE : FSA_RESULT::OK;
    }
    case Operation::GETSTATFILE:
    {
        OpenFile* open = file(r.request.cmdGetStatFile.fileHandle);
        if (!open) return FSA_RESULT::INVALID_FILE_HANDLE;
        fflush(open->file);
        Describe(open->path, r.response.cmdStatFile.statOut);
        return FSA_RESULT::OK;
    }
    case Operation::TRUNCATEFILE:
    {
        OpenFile* open = file(r.request.cmdTruncateFile.fileHandle);
        if (!open) return FSA_RESULT::INVALID_FILE_HANDLE;
        if (!open->canWrite) return FSA_RESULT::PERMISSION_ERROR;
        fflush(open->file);
        if (const FSA_RESULT result = Changing(*open); result != FSA_RESULT::OK) return result;
        fs::resize_file(open->content, open->position, e);
        Wrote(*open);
        return FromSystem(e);
    }
    case Operation::APPENDFILE:      // (room set aside for later writes: nothing to do on a PC)
        return file(r.request.cmdAppendFile.fileHandle) ? (FSA_RESULT)(uint32)r.request.cmdAppendFile.count : FSA_RESULT::INVALID_FILE_HANDLE;
    case Operation::OPENDIR: return OpenFolder(client, r);
    case Operation::READDIR: return ReadFolder(r);
    case Operation::REWINDDIR:
    case Operation::CLOSEDIR:
    {
        OpenFile* open = FromHandle(r.request.cmdCloseDir.dirHandle, true);
        if (!open) return FSA_RESULT::INVALID_DIR_HANDLE;
        if ((Operation)(uint32)r.operationType == Operation::CLOSEDIR) Close(*open);
        else open->position = 0;
        return FSA_RESULT::OK;
    }
    case Operation::CHANGEDIR:
    {
        const std::vector<std::string> parts = Parts(client, (const char*)r.request.cmdChangeDir.path);
        const Place place = Locate(parts);
        if (parts.size() >= 2 && !place.found) return FSA_RESULT::NOT_FOUND;
        client.folder = "/";
        for (const std::string& part : parts) client.folder += part + "/";
        return FSA_RESULT::OK;
    }
    case Operation::GETCWD:
        snprintf(r.response.cmdGetCWD.path, sizeof r.response.cmdGetCWD.path, "%s", client.folder.c_str());
        return FSA_RESULT::OK;
    case Operation::MAKEDIR:
    {
        const Place place = Locate(Parts(client, (const char*)r.request.cmdMakeDir.path));
        if (place.found) return FSA_RESULT::ALREADY_EXISTS;
        if (place.path.empty()) return FSA_RESULT::NOT_FOUND;
        if (!place.writable) return FSA_RESULT::PERMISSION_ERROR;
        fs::create_directory(place.path, e);
        if (!e) unfinished::MadeFolder(place.path);
        return FromSystem(e);
    }
    case Operation::REMOVE:
    {
        const std::vector<std::string> parts = Parts(client, (const char*)r.request.cmdRemove.path);
        const Place place = Locate(parts);
        if (!place.found) return FSA_RESULT::NOT_FOUND;
        if (!place.writable || parts.size() < 3) return FSA_RESULT::PERMISSION_ERROR;
        // (an open file: Windows refuses it; on Linux the game's writes would go into the copy set aside)
        if (IsOpen(place.path)) return FSA_RESULT::PERMISSION_ERROR;
        unfinished::Changed();
        return FromSystem(unfinished::Remove(place.path));
    }
    case Operation::RENAME: return Rename(client, r);
    case Operation::QUERYINFO:
    {
        const Place place = Locate(Parts(client, (const char*)r.request.cmdQueryInfo.query));
        if (!place.found) return FSA_RESULT::NOT_FOUND;
        if (r.request.cmdQueryInfo.queryType == FSA_QUERY_TYPE_STAT) Describe(place.path, r.response.cmdQueryInfo.queryStat.stat);
        else if (r.request.cmdQueryInfo.queryType == FSA_QUERY_TYPE_FREESPACE) r.response.cmdQueryInfo.queryFreeSpace.freespace = kFreeSpace;
        else if (r.request.cmdQueryInfo.queryType == FSA_QUERY_TYPE_DEVICE_INFO)
        {
            auto& info = r.response.cmdQueryInfo.queryDeviceInfo.info;
            memset(&info, 0, sizeof info);
            info.deviceSectorSize = 512;
            info.deviceSizeInSectors = kFreeSpace / 512;
        }
        else return FSA_RESULT::INVALID_PARAM;
        return FSA_RESULT::OK;
    }
    case Operation::FLUSHQUOTA: return FSA_RESULT::OK;
    case Operation::CHANGEMODE:      // (nothing keeps a file's permissions here)
        return Locate(Parts(client, (const char*)r.request.cmdChangeMode.path)).found ? FSA_RESULT::OK : FSA_RESULT::NOT_FOUND;
    default: return FSA_RESULT::INVALID_PARAM;
    }
}
// How much of it the disk takes: all, but in the tests as if the disk were full after so many bytes
size_t Room(size_t size, uint64 position)
{
    const uint64 most = unfinished::LargestFile();
    return position >= most ? 0 : (size_t)std::min<uint64>(size, most - position);
}
// Reading and writing, to and from a buffer of ours: the game's memory changes when it is told, not before.
FSA_RESULT Transfer(Request& r, std::vector<uint8>& bytes, bool writes)
{
    const uint32 each = r.request.cmdReadFile.size;
    OpenFile* open = FromHandle(r.request.cmdReadFile.fileHandle, false);
    if (!open) return FSA_RESULT::INVALID_FILE_HANDLE;
    if (writes && !open->canWrite) return FSA_RESULT::PERMISSION_ERROR;
    if (r.request.cmdReadFile.flag & FSA_CMD_FLAG_SET_POS) open->position = r.request.cmdReadFile.filePos;
    if (writes && open->appends) { fflush(open->file); open->position = SizeOf(open->content); }
    if (writes)
        if (const FSA_RESULT result = Changing(*open); result != FSA_RESULT::OK) return result;
    if (!SeekTo(open->file, open->position)) return FSA_RESULT::FATAL_ERROR;      // (after that: it may have become another file)
    const size_t done = writes ? fwrite(bytes.data(), 1, Room(bytes.size(), open->position), open->file) : fread(bytes.data(), 1, bytes.size(), open->file);
    open->position += done;
    if (writes)
    {
        Wrote(*open);
        const bool flushed = !fflush(open->file);
        if (!flushed || done < bytes.size()) WriteFailed(open);
        if (!flushed) return FSA_RESULT::FATAL_ERROR;
    }
    if (!writes) bytes.resize(done);
    return each ? (FSA_RESULT)(done / each) : FSA_RESULT::OK;
}

// The guest thread that tells the game: on the console the answers of the file service come on one too.
void AnswerThread(PPCContext& __restrict, uint8_t* __restrict)
{
    for (;;)
    {
        coreinit::OSWaitSemaphore(s_answered.GetPtr());
        __OSLockScheduler();
        const Answer answer = s_answers.front();
        s_answers.pop_front();
        __OSUnlockScheduler();
        PPCCoreCallback(answer.callback, answer.result, answer.context);
    }
}
}

bool HasCard() { return !s_card.empty(); }
void MakeSaveFolder(const char* name)
{
    if (s_save.empty()) return;
    // (by the thread that does all work with files: the game may have removed that folder a moment ago)
    HostWork(Espresso::CORE_CLOCK / 1000, [name] {
        const fs::path folder = PathFromUtf8(s_save) / name;
        std::error_code e;
        fs::create_directories(folder, e);
        if (!e) unfinished::MadeFolder(folder);
    });
}
void InitializeFiles(const std::string& contentFolder, const std::string& saveFolder, const std::string& cardFolder, const std::string& consoleFolder,
                     const std::string& memoryFolder)
{
    s_content = contentFolder;
    s_console = consoleFolder;
    s_toldContent = false;
    s_save = saveFolder;
    s_card = cardFolder;
    s_memory = memoryFolder;
    std::error_code e;
    for (const std::string& folder : { s_save, s_card })
        if (!folder.empty()) fs::create_directories(PathFromUtf8(folder), e);     // (the first start)
    // The Mii Maker's folder, which every console has: games' Mii library makes its list of Miis there, and gives up without it
    if (!s_memory.empty()) fs::create_directories(PathFromUtf8(s_memory) / "usr/save/00050010/1004a100/user/common/db", e);
    if (const std::string tell = unfinished::Begin({ PathFromUtf8(s_save), PathFromUtf8(s_card), PathFromUtf8(s_memory) }); !tell.empty()) TellPlayer("A save of the last run", tell);
    // (a save the game removed goes for good after the quiet time also when no file request follows: else one the player
    // deleted would be there again after the program was killed, or crashed, much later)
    SetIdleWork(Tidy);
    coreinit::OSInitSemaphore(s_answered.GetPtr(), 0);
    coreinit::OSCreateThreadType(s_thread.GetPtr(), MakeCallable(AnswerThread), 0, nullptr, s_stack.GetPtr() + s_stack.GetByteSize(),
                                 (sint32)s_stack.GetByteSize(), 1, 7, OSThread_t::THREAD_TYPE::TYPE_IO);
    coreinit::OSResumeThread(s_thread.GetPtr());
#ifdef _WIN32
    // (Microsoft's C library stops at 512 open files, the console at kMostHandles; twice that leaves room for ours)
    if (_getmaxstdio() < 2 * (int)kMostHandles) _setmaxstdio(2 * (int)kMostHandles);
#else
    // (the same elsewhere: a program started from the Mac's Finder may have 256 files open until it asks for more)
    rlimit files{};
    const rlim_t wanted = 2 * kMostHandles;
    if (!getrlimit(RLIMIT_NOFILE, &files) && files.rlim_cur < wanted)
    {
        files.rlim_cur = std::min(wanted, files.rlim_max);
        setrlimit(RLIMIT_NOFILE, &files);
    }
#endif
}
void ResetFiles(bool cutOff)
{
    // (one that could not be written all the way, the disk full say, gets its old content back also when the game
    // leaves by itself without closing it: else the half file would stay and the old save be thrown away)
    const SaveWriting writing;   // (from the first file that is closed to the last that takes its place)
    SetIdleWork(nullptr);        // (the works' thread has ended already: End below does the last tidying)
    std::vector<fs::path> whole;
    for (const OpenFile& open : s_open)
        if (open.used && !open.isFolder && unfinished::IsBeingMade(open.path))
        {
            // (one that is changed and kept open takes its place a last time, unless the game was at it this moment)
            const bool half = std::any_of(s_open.begin(), s_open.end(), [&](const OpenFile& other) {
                return other.used && other.changed && SamePath(other.path, open.path) &&
                       (other.failed || other.emptied || (other.unplaced && unfinished::Now() - other.wrote < kRest));
            });
            if (!half) whole.push_back(open.path);
        }
    for (OpenFile& open : s_open)
        if (open.used)
        {
            const fs::path path = open.path;
            const bool failed = open.failed;
            Close(open);
            if (failed) unfinished::Drop(path);
        }
    for (const fs::path& path : whole) unfinished::Finish(path, false);
    using enum unfinished::Ended;
    std::string why;
    if (const unfinished::Ended how = unfinished::End(cutOff, why); how == NotSaved) TellPlayer("A new save could not take the old one's place", why);
    else if (how != Whole)
        TellPlayer("The last save does not count", std::string("The game was ended while it was still saving. ") +
                   (how == EarlierKept ? "What it wrote last does not count. The file is as it was a moment before that, which may be in the middle of a save." :
                    how == OldOnesKept ? "The save from before that was kept." : "What it had begun to write is removed; there was no save of that name before."));
    s_toldFailure = false;
    s_nextCheck = 1;
    for (Client& client : s_clients) client = {};
    s_answers.clear();
}
sint32 OpenFileClient()
{
    __OSLockScheduler();
    sint32 handle = 0;
    for (size_t i = 0; i < s_clients.size() && !handle; i++)
        if (!s_clients[i].used)
        {
            s_clients[i] = { "/", true };
            handle = (sint32)i + 1;
        }
    __OSUnlockScheduler();
    return handle;
}
void CloseFileClient(sint32 handle)
{
    __OSLockScheduler();
    if (handle >= 1 && (size_t)handle <= s_clients.size()) s_clients[(size_t)handle - 1].used = false;
    __OSUnlockScheduler();
}
// For the log: what a request that was refused asked for (many games look for files that needn't be there)
static void LogRefused(const Request& r, sint32 result)
{
    const char* what = nullptr;
    switch ((Operation)(uint32)r.operationType)
    {
    case Operation::OPENFILE: what = (const char*)r.request.cmdOpenFile.path; break;
    case Operation::OPENDIR: what = (const char*)r.request.cmdOpenDir.path; break;
    case Operation::QUERYINFO: what = (const char*)r.request.cmdQueryInfo.query; break;
    case Operation::MAKEDIR: what = (const char*)r.request.cmdMakeDir.path; break;
    case Operation::REMOVE: what = (const char*)r.request.cmdRemove.path; break;
    case Operation::CHANGEDIR: what = (const char*)r.request.cmdChangeDir.path; break;
    default: break;
    }
    if (what) LOG_DEBUG("file request {} for {}: answered {}", (uint32)r.operationType, what, result);
}
static void Submit(Request* request, std::function<void(sint32)> then)
{
    struct Work { Request* request; std::vector<uint8> bytes; FSA_RESULT result; };
    auto work = std::make_shared<Work>(Work{ request, {}, FSA_RESULT::FATAL_ERROR });
    const Operation operation = (Operation)(uint32)request->operationType;
    const bool reads = operation == Operation::READ, writes = operation == Operation::WRITE;
    const sint32 client = request->fsaDevHandle;
    if (client < 1 || (size_t)client > s_clients.size()) GameFailed("The game uses a file client it has not opened.");
    if (reads || writes)
    {
        work->bytes.resize(request->ioctlvVec[1].size);
        if (writes) unfinished::Changed();
        if (writes) memcpy(work->bytes.data(), request->ioctlvVec[1].baseVirt.GetPtr(), work->bytes.size());
    }
    const uint64 cycles = kEachRequest + kCyclesPerByte * work->bytes.size();
    HostWorkThen(cycles,
        [work, reads, writes, client] {
            if (reads && LastWork()) return;     // (nobody will look at it)
            Tidy();
            work->result = reads || writes ? Transfer(*work->request, work->bytes, writes) : Do(*work->request, s_clients[(size_t)client - 1]);
            if ((sint32)work->result < 0) LogRefused(*work->request, (sint32)work->result);
        },
        [work, reads, then = std::move(then)] {
            if (reads && !work->bytes.empty())
            {
                memcpy(work->request->ioctlvVec[1].baseVirt.GetPtr(), work->bytes.data(), work->bytes.size());
                coreinit::DCFlushRange(work->request->ioctlvVec[1].baseVirt.GetMPTR(), (uint32)work->bytes.size());      // (the drawing learns of it)
            }
            then((sint32)work->result);
        });
}
void SubmitFileRequest(Request* request, MPTR callback, void* context)
{
    Submit(request, [callback, context](sint32 result) {
        s_answers.push_back({ callback, MEMPTR<void>(context), result });
        coreinit::OSSignalSemaphoreInternal(s_answered.GetPtr(), false);
    });
}
sint32 DoFileRequest(Request* request)
{
    StackAllocator<coreinit::OSThreadQueue> queue;
    coreinit::OSThreadQueue* waiting = queue.GetPointer();
    coreinit::OSInitThreadQueue(waiting);
    sint32 answer = 0;
    __OSLockScheduler();
    Submit(request, [&answer, waiting](sint32 result) { answer = result; waiting->wakeupEntireWaitQueue(false); });
    waiting->queueAndWait(coreinit::OSGetCurrentThread());
    __OSUnlockScheduler();
    return answer;
}
}
