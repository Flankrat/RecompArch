// SPDX-License-Identifier: GPL-3.0-or-later
//
// A PlayStation 2 memory card in one file, in the format PCSX2 uses (.ps2: 8 MB, each page of 512 bytes followed by 16 check bytes),
// so players can bring their cards along and take them away again.
//
// WHAT THIS IS, IN PLAIN WORDS
// A card is a small disk: a page that describes it, a table that says which piece of a file comes after which, folders, files. A
// program opens, reads and writes files on it; this class does what the card's driver does on the console.
//
// The most important rule: a save is never lost. When a program closes a file it wrote, the whole card is written beside the old
// one, forced to the disk, and then takes its place in one step. Only then the program hears that it worked. Whoever ends the
// program at any moment finds the card from before or the card from after, never half of one. If the disk is full, the program gets
// an error, the file on the disk stays, and the card in memory goes back to what the file says.
// Many games replace a save by deleting it or beginning it anew, and only then write the new one. Until that is closed the old save is "owed": closed files beside
// it wait for a second of quiet, and with nothing closed the card's file stays as it was for half a minute. So whoever ends the program meanwhile has the old save.
// A file the program keeps open and changes in place goes to the disk every five seconds. New folders and new names wait for a second of quiet.
// Taking the card out never writes half a save either: what a program hadn't finished is dropped, and the file stays as it was.
// When another program holds the card's file, the new card is kept beside it (save_file.h) and tried again; it counts at the next start.
//
// The card's layout: Ross Ridge's "PlayStation 2 Memory Card File System" and his program mymc (both public domain). Written new.
#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace ps2
{
class MemoryCard
{
public:
    enum Result : int32_t // what the card's driver answers on the console
    {
        OK = 0, NO_FORMAT = -2, FULL = -3, NO_ENTRY = -4, DENIED = -5, NOT_EMPTY = -6, TOO_MANY = -7, NO_CARD = -12
    };
    enum Flags : uint32_t { READ = 1, WRITE = 2, NEW_FOLDER = 0x40, CREATE = 0x200, TRUNCATE = 0x400 }; // for Open
    enum Mode : uint16_t // bits of an entry in a folder
    {
        M_READ = 1, M_WRITE = 2, M_RUN = 4, M_NO_COPY = 8, M_FILE = 0x10, M_FOLDER = 0x20, M_CLOSED = 0x80, M_0400 = 0x400, M_HIDDEN = 0x2000, M_EXISTS = 0x8000
    };
    enum Change : uint32_t { C_CREATED = 1, C_MODIFIED = 2, C_MODE = 4, C_NAME = 0x10 }; // for SetInfo
    using Time = std::array<uint8_t, 8>; // 0, seconds, minutes, hours, day, month, year (two bytes); always Japan's
    struct Entry
    {
        uint16_t mode = 0;
        uint32_t length = 0, attr = 0;
        Time created{}, modified{};
        std::string name;
    };
    static constexpr int MAX_FILES = 5;

    ~MemoryCard() { Eject(); }
    // Puts the card of this file in; a file that doesn't exist becomes a new, formatted card (and is written with the first save). False, with
    // a sentence for the log, when the file is no card or a broken one: it is never written to then, and there is no card.
    bool Insert(const std::filesystem::path& file, std::string& problem);
    // Takes the card out. What still waits is written, unless the program is in the middle of something (`cut`: it was ended there): a file just being written, an
    // old save deleted and no new one yet. That is dropped, and `dropped` says so. A file that is open but was at rest for half a second counts as finished, unless
    // it is to replace an older save. wait_ms: how long it is tried while another program holds the card's file. False when it couldn't be put in its place.
    bool Eject(bool cut = false, int wait_ms = 500);
    bool Waits() const { return !before_.empty(); } // something has changed since the file was written
    // For half a second of the console's time nothing has changed, and no file is just being written: a good moment to take it out.
    bool Quiet() const { return untouched_ >= 30 && (before_.empty() || !Unfinished() || owed_.empty()); }
    bool Present() const { return !image_.empty(); }
    bool Formatted() const { return Present() && count_; }

    // The driver's calls. A path begins at the card's root ("/GAME/file") or at the current folder. Below zero: a Result.
    int32_t Open(const std::string& path, uint32_t flags); // a number for the calls below; NEW_FOLDER: makes a folder instead
    int32_t Close(int32_t file);
    int32_t Read(int32_t file, void* out, uint32_t size);
    int32_t Write(int32_t file, const void* in, uint32_t size);
    int32_t Seek(int32_t file, int32_t offset, uint32_t from); // from 0 the start, 1 here, 2 the end
    int32_t Flush(int32_t file);
    int32_t Delete(const std::string& path);
    // Entries that fit a pattern in the last part ("/GAME/*"); `more`: goes on where the last call stopped. Gives their number.
    int32_t List(const std::string& pattern, bool more, uint32_t most, std::vector<Entry>& out);
    int32_t Info(const std::string& path, Entry& out);
    int32_t SetInfo(const std::string& path, uint32_t what, const Entry& in);
    int32_t ChangeFolder(const std::string& path);
    std::string Folder() const;            // the current one, "/" for the root
    int32_t FreeEntries(const std::string& folder); // how many entries fit into it before it grows
    uint32_t Free() const;                 // in pieces of 1,024 bytes
    int32_t Format();
    int32_t Unformat();
    void HalfPicture(); // 60 times a second of the console's time: writes what has waited long enough

    std::function<int64_t()> clock; // seconds since 1970; empty: the PC's clock
    std::string problem;            // why the file couldn't be written the last time, in words; empty when it could
    bool kept = false;              // ... but the new card lies whole beside the old one and is tried again
    bool dropped = false;           // Eject left out something the program hadn't finished
    // Set by whoever ends the program: it only finishes its save, and the console runs as fast as it can, so its half minute would be over in a moment.
    // From then on only a closed file and Eject write to the disk.
    bool ending = false;
    std::string note;               // after Insert: what the player should know about a card that was kept beside the old one; mostly empty
    // For the tests: called before every step of writing the file. FAIL: this step doesn't work. GONE: the program has just been ended here.
    enum Step { GO, FAIL, GONE };
    std::function<Step(int step)> before_step;

private:
    struct Raw { uint8_t b[512]; };
    struct Dir { uint32_t first, length, in, index; }; // where it begins, entries, and where its own entry is
    struct File
    {
        bool used, broken, changed;
        uint32_t flags, position, in, index;
        std::string path;
    };
    struct Search { Dir dir; uint32_t next; std::string pattern; bool active; };

    void Get(uint32_t cluster, uint32_t offset, void* out, uint32_t size) const;
    void Put(uint32_t cluster, uint32_t offset, const void* in, uint32_t size);
    void PutPage(uint32_t page, uint32_t offset, const void* in, uint32_t size);
    bool ReadTables(std::string& why);
    void Build(uint32_t clusters); // an empty card
    void SetNext(uint32_t cluster, uint32_t v);
    std::vector<uint32_t> Chain(uint32_t first) const;
    uint32_t Take(); // a free piece, zeroed, as the end of a chain
    void Release(uint32_t first);
    bool ReadEntry(const Dir& d, const std::vector<uint32_t>& chain, uint32_t index, Raw& out) const;
    Raw EntryAt(uint32_t in, uint32_t index, uint32_t& cluster, uint32_t& offset) const;
    void WriteEntry(uint32_t in, uint32_t index, const Raw& r);
    Dir Root() const;
    std::vector<std::string> Parts(const std::string& path) const;
    int32_t Walk(const std::vector<std::string>& parts, Dir& out) const;       // the folder these name
    int32_t FindIn(const Dir& d, const std::string& name, uint32_t& index, Raw& out) const;
    int32_t Add(Dir& d, const std::string& name, uint16_t mode, uint32_t& index);
    File* Handle(int32_t file);
    bool IsOpen(uint32_t in, uint32_t index) const;
    Time Now() const;
    int32_t Commit(); // the card to the disk; on failure everything since the last time is undone
    int32_t WriteFile(int wait_ms); // wait_ms: how long it is tried while another program holds the old file
    void Undo();
    bool Unfinished() const; // a file is open and changed
    void Paid(const std::string& path); // this save is there again

    std::filesystem::path file_;
    std::vector<uint8_t> image_;                       // all pages with their check bytes
    std::map<uint32_t, std::vector<uint8_t>> before_;  // pages changed since the file was written, as they were
    std::vector<uint32_t> next_, table_at_;            // the table of pieces, and where its parts lie
    std::vector<uint8_t> bad_;                         // blocks that take nothing new
    uint32_t clusters_ = 0, first_ = 0, count_ = 0, used_ = 0, limit_ = 0; // the card, where files begin, how many pieces there are, are taken, may be taken
    File files_[MAX_FILES]{};
    Search search_{};
    std::vector<std::string> folder_;
    int waited_ = 0, untouched_ = 60; // half pictures: that a change waits; since the last change
    std::vector<std::string> owed_;    // saves the card's file still has, which the program has deleted or begun anew
    bool closed_ = false;              // a file was closed since the card's file was written
};
} // namespace ps2
