// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Puts an update's files in place, and finishes one that was cut off (the PC switched off, the
// program ended). Used by RecompArch-Updater (tools/recomparch_updater), which does the work, and
// by the hub (ui/updater.cpp), which looks whether there is any left.
//
// What was done is worked out from the files' CONTENT, never from which files are there: a virus
// scanner, a release unpacked by hand or a second program change that too. There is one piece of
// code for updating and for finishing: look at every file, put right what isn't, look again.
//
// Everything it needs lies in a folder of its own beside the program, updating/:
//   new/ backup/   copies of the new release's changed files, and of what lay in their places
//   aside/         files that were in the way: ones in use, and ones nobody knows (these stay)
//   journal.json   what the update changes. It is written last, so: it is there = the update began
//   lock           held by the updater, or by a hub that prepares an update. Never deleted
// A LATER start of the hub looks at every file once more and only then clears this up.
//
// (Not for the Mac: it has no update files, the hub shows the release's page there. Changing single
// files would break the bundle's signature.)
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace update
{
constexpr const char* kOurFolder = "updating";
constexpr const char* kListFile = "update_files.json";   // the program's list of its own files
#ifdef _WIN32
constexpr const char* kUpdaterFile = "RecompArch-Updater.exe";
#else
constexpr const char* kUpdaterFile = "RecompArch-Updater";
#endif

struct ListedFile
{
    uint64_t size = 0;
    std::string sha256;
    bool exec = false;   // Linux: a program or library, which needs the right to run
};
// A release's list of files (tools/make_update_files.py): path -> size and SHA-256
bool ParseList(const std::string& text, std::map<std::string, ListedFile>& out);
// A path from a list or a zip as a relative one with /, or "" for one that would leave the folder
// or has a control character
std::string SafeRelative(const std::string& name);
// The lists of shader keys grow while the player plays: they are only added to
bool IsKeyList(const std::string& path);

// A file's SHA-256: "" when there is none, "?" when it can't be read (or isn't a file)
std::string HashOf(const std::filesystem::path& file);

// Only one program works on the files. The system holds the lock and takes it back when the program
// ends; programs it starts don't inherit it.
class Lock
{
public:
    enum class State { Ours, Updater, Hub, Impossible };   // who has it; Impossible: a folder that can't be written to
    State Take(const std::filesystem::path& root, bool updater);
    void Drop();
    Lock() = default;
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    ~Lock() { Drop(); }

private:
    intptr_t m_handle = -1;
};

struct Journal
{
    struct Entry
    {
        std::string path, before, after;   // SHA-256, "" for no file
        bool exec = false, execBefore = false;
    };
    std::string version, start;    // of the new release; the program to start afterwards
    std::string updater;           // SHA-256 of the updater kept in updating/
    std::string why;               // why it was turned back
    bool forwards = true;          // false: only back from now on
    bool finished = false;         // everything after the files is done too, in this direction
    int tries = 0;                 // how often the hub had to start the updater for it
    std::vector<Entry> files;      // in the order they are put in place
    std::vector<std::pair<std::string, std::string>> removed;   // path and SHA-256 of what the new release no longer has
    std::vector<std::pair<std::string, std::string>> keyLists;  // path and the SHA-256 of the piece that is added to it
};
bool JournalThere(const std::filesystem::path& root);
bool ReadJournal(const std::filesystem::path& root, Journal& out);
bool WriteJournal(const std::filesystem::path& root, const Journal& j);   // whole and on the disk, or as it was

// How the files are now
struct View
{
    bool allNew = true, allOld = true;    // in place
    bool canNew = true, canOld = true;    // ... or there is a good copy
    bool unknown = false;                 // a file in place is neither
    std::vector<std::string> now;         // each entry's SHA-256
    std::string lost;                     // a new file that is nowhere
};
View LookAt(const std::filesystem::path& root, const Journal& j);
// Whether the folder is one whole release by the list that lies in it (somebody unpacked it)
bool WholeRelease(const std::filesystem::path& root);
// Whether the updater has nothing left to do
bool Settled(const std::filesystem::path& root, const Journal& j, const View& v);

enum class Result
{
    Installed,
    Unchanged,   // it couldn't begin: nothing was changed
    PutBack,
    Dropped,     // the folder is another whole release: left alone
    Stuck,       // not finished: the journal stays, for another try
};
struct Report
{
    Result result = Result::Unchanged;
    std::string version, start, why;
};
using LogFn = std::function<void(const std::string&)>;
// Finishes the update there is a journal for, else begins the one in update/ (its plan.txt; not with
// finishOnly). self: the updater's own file. The caller holds the lock.
Report Apply(const std::filesystem::path& root, const std::filesystem::path& self, bool finishOnly, const LogFn& log);
// Removes what an update left in updating/ (not the lock, and not a file in aside/ that nobody knows)
void ClearUp(const std::filesystem::path& root);

// For tools/update_test: called after each change on the disk (it may throw: the PC is switched off
// there), and before each file is written (false: the disk is full)
inline std::function<void()> g_applyChanged;
inline std::function<bool()> g_applyMayWrite;
inline bool g_applyFlushes = true;   // false: doesn't wait for the disk (thousands of made-up updates)
inline int g_applyTries = 50;        // for a file that is in use, a tenth of a second each
}   // namespace update
