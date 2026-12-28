// SPDX-License-Identifier: GPL-3.0-or-later
// The save data part of cellSysutil (cellSaveData*). A save is a folder, /dev_hdd0/home/00000001/savedata/<name>, with the
// files of the game and a PARAM.SFO. The game never opens these itself: it gives functions, and is asked through them
// which save, what to do with it, and then file by file what to read, write or delete.
// Names, ids, numbers and structures from PSL1GHT's sysutil/save.h and libsysutil export list (MIT, 44970be); the
// keys of PARAM.SFO from the PS3 Developer wiki's page "PARAM.SFO".
//
// NOTHING HALF DONE: everything the game asks for happens in memory. When it is finished, the whole folder is written
// new beside the old one, and the two change places. Whenever the PC's program ends in between, the old or the new save
// is there, whole (Recover). A save with a file that can't be read is never written: the new folder would lack that file.
// NO MENU YET: where the console shows a list and lets the player choose, the choice is made here, and logged. Loading takes the
// save the game puts first; saving takes a new one, if the game offers that, so that no other is written over.
// Where it doesn't, the older save is written over, and the player is told.
#include "../loader/sfo.h"
#include "../lv2/lv2.h"
#include "../../platform/save_file.h"
#include "../../platform/utf8_path.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>

namespace ps3::lv2
{
namespace
{
namespace fs = std::filesystem;
constexpr uint32_t kCancelled1 = 1, kFinished = 2 /* ours */, kErrorCallback = 0x8002B401, kErrorDisk = 0x8002B402, kErrorArgument = 0x8002B404, kErrorDamaged = 0x8002B406, kErrorFailed = 0x8002B407, kErrorInUse = 0x8002B408;
constexpr uint32_t kDirRoom = 32, kFileRoom = 13, kEntry = 48, kFileEntry = 56;
constexpr uint32_t kResultSize = 20, kListInSize = 76, kListOutSize = 24, kStatusInSize = 1704, kFileInSize = 68, kFileOutSize = 48;
constexpr int32_t kFreeKB = 32 * 1024 * 1024; // as in game.cpp
constexpr size_t kMostBytes = 256u << 20;     // of one file
const char* const kRoot = "/dev_hdd0/home/00000001/savedata";
const char* const kProtected = "RECOMPARCH_PROTECTED"; // our own key: which files the game called protected (the console keeps that elsewhere)
bool s_busy = false, s_overlay = false;

bool GoodName(const std::string& n, size_t room, bool dot)
{
    if (n.empty() || n.size() >= room || n[0] == '.') return false;
    for (const char ch : n)
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || (dot && ch == '.'))) return false;
    return n.back() != '.';
}
void PutText(uint32_t at, const std::string& text, uint32_t room)
{
    if (!Memory_Usable(at, room)) throw BadAddress();
    std::memset(g_memory + at, 0, room);
    std::memcpy(g_memory + at, text.data(), std::min<size_t>(text.size(), room - 1));
}

// ---- a save on the PC
struct Save
{
    std::string name;
    std::map<std::string, std::vector<uint8_t>> files;
    Sfo sfo;
    bool there = false, damaged = false;
    std::string unreadable; // one of its files that can't be read now, which isn't the same as damaged: it may be whole
    int64_t time = 0;
};
fs::path Folder(const std::string& name) { return Files_OnThePc(std::string(kRoot) + "/" + name); }
fs::path Beside(const std::string& name, const char* what) { return Files_OnThePc(kRoot) / fs::path("." + name + what); }
void Recover(const std::string& name) // after a program that ended while two folders changed places
{
    std::error_code e;
    const fs::path here = Folder(name), old = Beside(name, ".old");
    if (here.empty()) return;
    fs::remove_all(Beside(name, ".new"), e);
    if (!fs::exists(old, e)) return;
    std::string why;
    if (fs::exists(here, e)) fs::remove_all(old, e);
    else if (!SaveFile_Rename(old, here, &why, 200)) Log("save data: " + name + " can't be brought back: " + why);
}
int64_t TimeOf(const fs::path& p)
{
    std::error_code e;
    const auto t = fs::last_write_time(p, e);
    if (e) return 0;
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch() + (t - fs::file_time_type::clock::now())).count();
}
Save Open(const std::string& name, bool contents = true)
{
    Save s;
    s.name = name;
    Recover(name);
    std::error_code e;
    const fs::path here = Folder(name);
    if (here.empty() || !fs::is_directory(here, e)) return s;
    s.there = true;
    for (fs::directory_iterator it(here, e), end; !e && it != end; it.increment(e))
    {
        const std::string file = PathToUtf8(it->path().filename());
        std::error_code unknown; // (then it counts as a file: better one too many than one forgotten)
        if (SaveFile_IsHelper(it->path()) || (!it->is_regular_file(unknown) && !unknown)) continue;
        s.time = std::max(s.time, TimeOf(it->path()));
        std::vector<uint8_t> bytes;
        bool there = false;
        if (file == "PARAM.SFO")
        {
            std::string why;
            if (!SaveFile_Read(it->path(), bytes, &there)) s.unreadable = file;
            else if (!Sfo_Read(bytes.data(), bytes.size(), s.sfo, &why)) s.damaged = true;
            continue;
        }
        if (contents && (it->file_size(unknown) > kMostBytes || !SaveFile_Read(it->path(), bytes, &there))) s.unreadable = file;
        s.files[file] = std::move(bytes);
    }
    if (e) s.unreadable = "(its folder: " + e.message() + ")"; // (there may be more in it)
    if (s.sfo.Text("CATEGORY").empty()) s.damaged = true; // (no PARAM.SFO at all)
    return s;
}
bool Close(Save& s)
{
    const fs::path here = Folder(s.name), fresh = Beside(s.name, ".new"), old = Beside(s.name, ".old");
    std::error_code e;
    std::string why;
    if (here.empty()) return false;
    fs::remove_all(fresh, e);
    fs::create_directories(fresh, e);
    if (e) return Log("save data: " + e.message()), false;
    s.sfo.SetText("CATEGORY", "SD", 4);
    s.sfo.SetText("SAVEDATA_DIRECTORY", s.name, 64);
    bool good = SaveFile_Replace(fresh / "PARAM.SFO", Sfo_Write(s.sfo), &why);
    for (const auto& [file, bytes] : s.files) good = good && SaveFile_Replace(fresh / PathFromUtf8(file), bytes, &why);
    if (good && s.there) good = SaveFile_Rename(here, old, &why, 1000);
    if (good && !SaveFile_Rename(fresh, here, &why, 1000)) good = false, Recover(s.name);
    if (!good) Log("save data: " + s.name + " was not saved: " + why);
    else fs::remove_all(old, e);
    fs::remove_all(fresh, e);
    return good;
}

// ---- what the game's functions get and give. All of it lies in one piece of memory, taken for the time of one call.
struct Asked
{
    uint32_t version = 0, dialog = 0, list = 0, buffer = 0, choose = 0, status = 0, file = 0;
    uint64_t user = 0;
    std::string name; // the folder, where the game says it itself
    bool load = false, menu = false;
};
struct Room
{
    uint32_t at = Memory_NewStack(0x10000);
    ~Room() { if (at) Memory_FreeStack(at); }
    uint32_t result() const { return at; }
    uint32_t in() const { return at + 0x100; }
    uint32_t out() const { return at + 0x1000; }
};
// One of the game's functions; false: it doesn't want to go on
bool Ask(Ppu& c, const Room& r, uint32_t function, uint64_t user)
{
    std::memset(g_memory + r.result(), 0, kResultSize);
    Write<uint32_t>(r.result() + 16, uint32_t(user));
    CallProgram(c, function, { r.result(), r.in(), r.out() });
    return Read<int32_t>(r.result()) == 0;
}
uint32_t Answered(const Room& r) // why it doesn't
{
    const int32_t v = Read<int32_t>(r.result());
    if (v == 1) return kOk;
    std::string text = "save data: the game stops with " + std::to_string(v);
    if (const uint32_t t = Read<uint32_t>(r.result() + 12); v == -5 && t) text += ": " + ReadText(t, 256);
    Log(text);
    return kErrorCallback;
}
std::vector<Save> Find(const std::string& prefixes, bool by_title, bool ascending)
{
    std::vector<Save> found;
    std::error_code e;
    const fs::path root = Files_OnThePc(kRoot);
    std::vector<std::string> names;
    for (fs::directory_iterator it(root, e), end; !e && it != end; it.increment(e))
    {
        std::string n = PathToUtf8(it->path().filename());
        if (n.size() > 5 && n[0] == '.' && n.substr(n.size() - 4) == ".old") n = n.substr(1, n.size() - 5);
        for (size_t from = 0; from <= prefixes.size() && GoodName(n, kDirRoom, false);)
        {
            const size_t to = std::min(prefixes.find('|', from), prefixes.size());
            if (n.compare(0, to - from, prefixes, from, to - from) == 0)
            {
                names.push_back(n);
                break;
            }
            from = to + 1;
        }
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    for (const std::string& n : names)
        if (Save s = Open(n, false); s.there) found.push_back(std::move(s));
    std::stable_sort(found.begin(), found.end(), [&](const Save& a, const Save& b) {
        if (by_title) return ascending ? a.sfo.Text("TITLE") < b.sfo.Text("TITLE") : b.sfo.Text("TITLE") < a.sfo.Text("TITLE");
        return ascending ? a.time < b.time : b.time < a.time;
    });
    return found;
}
// Which save: the game sees the list and names one, or (menu) gives the list for the player
uint32_t Choose(Ppu& c, const Room& r, Asked& a)
{
    if (!Memory_Usable(a.list, 16) || !a.choose) return kErrorArgument;
    const uint32_t prefix = Read<uint32_t>(a.list + 8), most = Read<uint32_t>(a.buffer), space = Read<uint32_t>(a.buffer + 32), place = Read<uint32_t>(a.buffer + 36);
    const std::vector<Save> found = Find(prefix ? ReadText(prefix, 256) : std::string(), Read<uint32_t>(a.list) == 1, Read<uint32_t>(a.list + 4) == 1);
    const uint32_t n = std::min<uint32_t>(uint32_t(found.size()), std::min(most, space / kEntry));
    if (n && !Memory_Usable(place, n * kEntry)) return kErrorArgument;
    std::memset(g_memory + place, 0, n * kEntry);
    for (uint32_t k = 0; k < n; k++)
    {
        PutText(place + k * kEntry, found[k].name, kDirRoom);
        PutText(place + k * kEntry + kDirRoom, found[k].sfo.Text("SAVEDATA_LIST_PARAM"), 8);
    }
    std::memset(g_memory + r.in(), 0, kListInSize);
    std::memset(g_memory + r.out(), 0, kListOutSize);
    Write<uint32_t>(r.in(), uint32_t(found.size()));
    Write<uint32_t>(r.in() + 4, n);
    Write<uint32_t>(r.in() + 8, place);
    if (!Ask(c, r, a.choose, a.user)) return Read<int32_t>(r.result()) == 1 ? kFinished : Answered(r);
    if (!a.menu)
    {
        const uint32_t name = Read<uint32_t>(r.out());
        a.name = name ? ReadText(name, kDirRoom) : std::string();
        return GoodName(a.name, kDirRoom, false) ? kOk : kErrorArgument;
    }
    const uint32_t focus = Read<uint32_t>(r.out()), count = Read<uint32_t>(r.out() + 8), entries = Read<uint32_t>(r.out() + 12), fresh = Read<uint32_t>(r.out() + 16);
    std::vector<std::string> names;
    for (uint32_t k = 0; k < std::min(count, 2048u); k++) names.push_back(ReadText(entries + k * kEntry, kDirRoom));
    if (!a.load && fresh) a.name = ReadText(Read<uint32_t>(fresh + 4), kDirRoom);
    else if (names.empty()) return Log("save data: there is none to choose"), kCancelled1; // (the console says so, and the player goes back)
    else
    {
        a.name = names.front();
        if (focus == 0 && Read<uint32_t>(r.out() + 4)) a.name = ReadText(Read<uint32_t>(r.out() + 4), kDirRoom);
        else if (focus == 2) a.name = names.back();
        else if (focus == 3 || focus == 4) // the latest, the oldest
            for (const Save *best = nullptr; const Save& s : found)
                if (std::find(names.begin(), names.end(), s.name) != names.end() && (!best || (focus == 3 ? s.time > best->time : s.time < best->time))) best = &s, a.name = s.name;
    }
    Log(std::string("save data: no list to choose from yet; ") + (a.load ? "loading " : "saving as ") + a.name);
    return GoodName(a.name, kDirRoom, false) ? kOk : kErrorArgument;
}

const std::pair<const char*, uint32_t> kKnown[] = { { "ICON0.PNG", 2 }, { "ICON1.PAM", 3 }, { "PIC1.PNG", 4 }, { "SND0.AT3", 5 } };
bool IsProtected(const Save& s, const std::string& file) { return ("/" + s.sfo.Text(kProtected) + "/").find("/" + file + "/") != std::string::npos; }
void MarkProtected(Save& s, const std::string& file, bool on)
{
    std::string all = "/" + s.sfo.Text(kProtected) + "/";
    if (all == "//") all = "/";
    if (const size_t at = all.find("/" + file + "/"); at != std::string::npos) all.erase(at, file.size() + 1);
    if (on) all += file + "/";
    s.sfo.SetText(kProtected, all.size() < 2 ? std::string() : all.substr(1, all.size() - 2), 4096);
}
uint32_t Texts(const Sfo& sfo, uint32_t at) // sysSaveSystemFileParam
{
    uint32_t level = 0;
    sfo.Number("PARENTAL_LEVEL", level);
    PutText(at, sfo.Text("TITLE"), 128);
    PutText(at + 128, sfo.Text("SUB_TITLE"), 128);
    PutText(at + 256, sfo.Text("DETAIL"), 1024);
    Write<uint32_t>(at + 1280, 0);
    Write<uint32_t>(at + 1284, level);
    PutText(at + 1288, sfo.Text("SAVEDATA_LIST_PARAM"), 8);
    return kOk;
}

uint32_t Status(Ppu& c, const Room& r, const Asked& a, Save& s)
{
    std::memset(g_memory + r.in(), 0, kStatusInSize);
    std::memset(g_memory + r.out(), 0, 12);
    Write<int32_t>(r.in(), kFreeKB);
    Write<uint32_t>(r.in() + 4, s.there ? 0 : 1);
    for (uint32_t k = 0; k < 3; k++) Write<int64_t>(r.in() + 8 + 8 * k, s.time);
    PutText(r.in() + 32, s.name, kDirRoom);
    if (s.there) Texts(s.sfo, r.in() + 64);
    const uint32_t most = Read<uint32_t>(a.buffer + 4), space = Read<uint32_t>(a.buffer + 32), place = Read<uint32_t>(a.buffer + 36);
    uint32_t n = 0;
    uint64_t kb = 0;
    for (const auto& [file, bytes] : s.files)
    {
        kb += (bytes.size() + 1023) / 1024;
        if (n >= most || (n + 1) * kFileEntry > space || file.size() >= kFileRoom) continue;
        const uint32_t at = place + n++ * kFileEntry;
        if (!Memory_Usable(at, kFileEntry)) return kErrorArgument;
        std::memset(g_memory + at, 0, kFileEntry);
        uint32_t type = IsProtected(s, file) ? 0 : 1;
        for (const auto& [name, number] : kKnown) type = file == name ? number : type;
        Write<uint32_t>(at, type);
        Write<uint64_t>(at + 8, bytes.size());
        for (uint32_t k = 0; k < 3; k++) Write<int64_t>(at + 16 + 8 * k, s.time);
        PutText(at + 40, file, kFileRoom);
    }
    Write<int32_t>(r.in() + 1620, int32_t(kb));
    Write<int32_t>(r.in() + 1624, s.there ? 1 : 0); // PARAM.SFO (the console's own files take more: unsettled)
    Write<uint32_t>(r.in() + 1628, uint32_t(s.files.size()));
    Write<uint32_t>(r.in() + 1632, n);
    Write<uint32_t>(r.in() + 1636, place);
    if (!Ask(c, r, a.status, a.user)) return Answered(r);
    const uint32_t set = Read<uint32_t>(r.out()), again = Read<uint32_t>(r.out() + 4);
    if (a.load) return s.there ? kOk : (Log("save data: " + s.name + " isn't there"), kErrorFailed); // (unsettled: which number)
    if (!s.there && !set) return kErrorArgument; // a new save needs its texts
    if (again == 2) s.files.clear(), s.sfo.SetText(kProtected, "", 4096);
    if (set)
    {
        if (!Memory_Usable(set, 1552)) throw BadAddress();
        s.sfo.SetText("TITLE", ReadText(set, 127), 128);
        s.sfo.SetText("SUB_TITLE", ReadText(set + 128, 127), 128);
        s.sfo.SetText("DETAIL", ReadText(set + 256, 1023), 1024);
        s.sfo.SetNumber("PARENTAL_LEVEL", Read<uint32_t>(set + 1284));
        s.sfo.SetText("SAVEDATA_LIST_PARAM", ReadText(set + 1288, 7), 8);
    }
    return kOk;
}
uint32_t FilesOf(Ppu& c, const Room& r, const Asked& a, Save& s)
{
    uint32_t before = 0; // how much the last one read or wrote
    for (;;)
    {
        std::memset(g_memory + r.in(), 0, kFileInSize);
        std::memset(g_memory + r.out(), 0, kFileOutSize);
        Write<uint32_t>(r.in(), before);
        if (!Ask(c, r, a.file, a.user)) return Answered(r);
        const uint32_t what = Read<uint32_t>(r.out()), type = Read<uint32_t>(r.out() + 8), name = Read<uint32_t>(r.out() + 28);
        const uint32_t offset = Read<uint32_t>(r.out() + 32), size = Read<uint32_t>(r.out() + 36), room = Read<uint32_t>(r.out() + 40), memory = Read<uint32_t>(r.out() + 44);
        std::string file = type >= 2 && type <= 5 ? kKnown[type - 2].first : name && type < 2 ? ReadText(name, kFileRoom) : std::string();
        if (!GoodName(file, kFileRoom, true) || file == "PARAM.SFO" || (a.load && what != 0)) return kErrorArgument;
        const auto f = s.files.find(file);
        if (what != 1 && f == s.files.end()) return Log("save data: " + s.name + " has no file " + file), kErrorFailed;
        if (what == 0)
        {
            const uint64_t left = offset < f->second.size() ? f->second.size() - offset : 0;
            before = uint32_t(std::min<uint64_t>(size ? std::min(size, room) : room, left)); // (a size of 0: all of it)
            if (before && !Memory_Usable(memory, before)) throw BadAddress();
            if (before) std::memcpy(g_memory + memory, f->second.data() + offset, before);
        }
        else if (what == 1)
        {
            if (size > kMostBytes || offset > kMostBytes || (room && size > room) || (size && !Memory_Usable(memory, size))) return kErrorArgument;
            std::vector<uint8_t>& bytes = s.files[file];
            bytes.resize(size_t(offset) + size); // it ends with what was written (unsettled for a piece from the middle of a file)
            if (size) std::memcpy(bytes.data() + offset, g_memory + memory, size);
            MarkProtected(s, file, type == 0);
            before = size;
        }
        else if (what == 2) s.files.erase(f), MarkProtected(s, file, false), before = 0;
        else return Log("save data, not there yet: file operation " + std::to_string(what)), kErrorArgument;
    }
}
uint32_t Whole(Ppu& c, Asked a, bool by_name)
{
    if (s_busy) return kErrorInUse;
    if (!Memory_Usable(a.buffer, 40) || !a.status || a.version != 0) return kErrorArgument;
    if (by_name && !GoodName(a.name, kDirRoom, false)) return kErrorArgument;
    const Room r;
    if (!r.at) return kErrorFailed;
    struct Busy { Busy() { s_busy = true; } ~Busy() { s_busy = false; } } busy;
    if (!by_name)
        if (const uint32_t e = Choose(c, r, a)) return e == kFinished ? kOk : e;
    Save s = Open(a.name);
    if (s.there && !s.unreadable.empty())
    {
        // (written now, the save would lose that file: only what was read goes into the new folder)
        const std::string what = a.name + " has a file that can't be read: " + s.unreadable;
        if (a.load) Log("save data: " + what);
        else TellPlayer("The game couldn't save", what + ". The older save stays as it is. Another program may have the file open, or it is too large.");
        return kErrorDisk;
    }
    if (a.load && s.there && s.damaged) Log("save data: " + a.name + " is damaged");
    if (a.load && s.there && s.damaged) return kErrorDamaged;
    const bool over = !a.load && a.menu && s.there; // (the player would have chosen it from a list)
    const std::string older = s.sfo.Text("TITLE").empty() ? a.name : s.sfo.Text("TITLE");
    if (const uint32_t e = Status(c, r, a, s)) return e;
    if (Read<int32_t>(r.result()) == 1) return kOk; // it is finished already
    if (a.file)
        if (const uint32_t e = FilesOf(c, r, a, s)) return e;
    uint64_t kb = 0;
    for (const auto& [file, bytes] : s.files) kb += bytes.size() / 1024;
    Sleep(After(20'000 + kb * 20)); // (as long as the disk may need: unsettled)
    if (a.load) return kOk;
    if (!Close(s)) return kErrorDisk;
    if (over) TellPlayer("An older save was written over", "The game asked which save to use. That list can't be shown yet, so the one the game suggests was taken: \"" + older + "\".");
    return kOk;
}

// ---- the functions: they differ in who chooses, in which arguments they have, and in which order
uint64_t Argument(Ppu& c, uint32_t n) { return n < 8 ? c.r[3 + n] : Read<uint64_t>(uint32_t(c.r[1]) + 112 + 8 * (n - 8)); }
enum Shape { kMenu, kFixed, kListAuto, kAuto };
template <Shape S, bool Load, bool OtherUser, bool Argument8> void Do(Ppu& c)
{
    Asked a;
    uint32_t n = 0;
    const auto next = [&] { return Argument(c, n++); };
    a.load = Load, a.menu = S == kMenu;
    a.version = uint32_t(next());
    if (OtherUser) next(); // there is one player
    if (S == kAuto)
    {
        const uint32_t name = uint32_t(next());
        a.name = name ? ReadText(name, kDirRoom) : std::string();
    }
    if (S == kAuto || S == kListAuto) a.dialog = uint32_t(next());
    if (S != kAuto) a.list = uint32_t(next());
    a.buffer = uint32_t(next());
    if (S != kAuto) a.choose = uint32_t(next());
    a.status = uint32_t(next());
    a.file = uint32_t(next());
    next(); // the container its memory would come from
    if (Argument8) a.user = next();
    AnswerError(c, Whole(c, a, S == kAuto));
}
uint32_t Delete(uint32_t) // the console shows all of the game's saves, and the player picks one
{
    Log("save data: no list to delete from yet");
    return kCancelled1;
}
void FixedDelete(Ppu& c)
{
    const uint32_t done = uint32_t(c.r[6]);
    Asked a;
    a.list = uint32_t(c.r[3]), a.buffer = uint32_t(c.r[4]), a.choose = uint32_t(c.r[5]), a.user = c.r[8];
    const Room r;
    if (!r.at || !Memory_Usable(a.buffer, 40)) return AnswerError(c, kErrorArgument);
    if (const uint32_t e = Choose(c, r, a)) return AnswerError(c, e == kFinished ? kOk : e);
    const Save s = Open(a.name);
    std::string why;
    std::error_code e;
    const bool good = s.there && SaveFile_Rename(Folder(a.name), Beside(a.name, ".new"), &why, 1000); // (".new": what is left of it is thrown away, not brought back)
    if (good) fs::remove_all(Beside(a.name, ".new"), e);
    if (done)
    {
        std::memset(g_memory + r.in(), 0, 112);
        Write<uint32_t>(r.in(), good ? kOk : kErrorFailed);
        PutText(r.in() + 4, a.name, kDirRoom);
        Write<int32_t>(r.in() + 40, kFreeKB);
        Ask(c, r, done, a.user);
    }
    AnswerError(c, good ? kOk : kErrorFailed);
}
uint32_t SetOverlay(uint32_t on)
{
    s_overlay = on != 0;
    return kOk;
}
uint32_t GetOverlay() { return s_overlay; }
} // namespace

void Saves_Start()
{
    s_busy = s_overlay = false;
    AddLibrary({ { "cellSysutil", 0xFBD5C856, Do<kAuto, true, false, true> }, { "cellSysutil", 0x8B7ED64B, Do<kAuto, false, false, true> },
                 { "cellSysutil", 0xC22C79B5, Do<kAuto, true, false, false> }, { "cellSysutil", 0xF8A175EC, Do<kAuto, false, false, false> },
                 { "cellSysutil", 0xCDC6AEFD, Do<kAuto, true, true, true> }, { "cellSysutil", 0x52AAC4FA, Do<kAuto, false, true, true> },
                 { "cellSysutil", 0x21425307, Do<kListAuto, true, false, true> }, { "cellSysutil", 0x4DD03A4E, Do<kListAuto, false, false, true> },
                 { "cellSysutil", 0x248BD1D8, Do<kListAuto, true, true, true> }, { "cellSysutil", 0x0E091C36, Do<kListAuto, false, true, true> },
                 { "cellSysutil", 0x2A8EADA2, Do<kFixed, true, false, true> }, { "cellSysutil", 0x2AAE9EF5, Do<kFixed, false, false, true> },
                 { "cellSysutil", 0x50183B44, Do<kFixed, true, false, false> }, { "cellSysutil", 0x41BC2CA1, Do<kFixed, false, false, false> },
                 { "cellSysutil", 0x6E7264ED, Do<kFixed, true, true, true> }, { "cellSysutil", 0x40B34847, Do<kFixed, false, true, true> },
                 { "cellSysutil", 0x1DFBFDD6, Do<kMenu, true, false, true> }, { "cellSysutil", 0x2DE0D663, Do<kMenu, false, false, true> },
                 { "cellSysutil", 0xEF5A353D, Do<kMenu, true, false, false> }, { "cellSysutil", 0x3DBD2314, Do<kMenu, false, false, false> },
                 { "cellSysutil", 0x39DD8425, Do<kMenu, true, true, true> }, { "cellSysutil", 0x0F03CFB0, Do<kMenu, false, true, true> },
                 { "cellSysutil", 0xCED17573, FixedDelete }, { "cellSysutil", 0xA4ED7DFE, LV2_CALL(Delete) }, { "cellSysutil", 0xEDADD797, LV2_CALL(Delete) },
                 { "cellSysutil", 0xE7FA820B, LV2_CALL(SetOverlay) }, { "cellSysutil", 0xB96F2F5D, LV2_CALL(GetOverlay) } });
}
} // namespace ps3::lv2
