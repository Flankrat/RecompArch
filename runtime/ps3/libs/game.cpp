// SPDX-License-Identifier: GPL-3.0-or-later
// cellGame and cellGameExec: which game this is, its PARAM.SFO, its folders, and the game's own data folders
// under /dev_hdd0/game (made, checked, deleted). Also cellSysutil's text settings and the disc-change callbacks.
// Names, ids, structures and the boot types from PSL1GHT's sysutil/game.h, gameexec.h, sysutil.h and the
// libsysgame / libsysutil_gameexec export lists (MIT, 44970be). The library's own return and error numbers
// aren't in PSL1GHT: "none yet" (2) is general knowledge, errors use the system's numbers (lv2.h), all
// marked unsettled. Every game starts with these calls, before it shows anything.
#include "../loader/sfo.h"
#include "../lv2/lv2.h"
#include "../../platform/save_file.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

namespace ps3::lv2
{
namespace
{
namespace fs = std::filesystem;
constexpr uint32_t kTypeNone = 0, kTypeDisc = 1, kTypeHdd = 2, kTypeData = 3; // gameexec.h SYS_GAME_GAMETYPE_*
constexpr uint32_t kNoneYet = 2;            // DataCheck: that folder doesn't exist yet (unsettled)
constexpr uint32_t kDirRoom = 32, kPathRoom = 128;   // gameexec.h DIRNAME_SIZE, PATH_MAX
constexpr int32_t kFreeKB = 32 * 1024 * 1024;        // the disk is never full: 32 GiB free (unsettled)
constexpr int32_t kNotCounted = -1;                  // game.h SYS_GAME_SIZEKB_NOTCALC (that a disc's size is this: unsettled)

enum class Step { None, Checked, Made, Permitted };
struct Content
{
    Step step = Step::None;
    uint32_t type = kTypeNone;
    std::string dir;     // its name under /dev_hdd0/game; "" for the disc
    std::string folder;  // the console's path of its folder: /dev_bdvd/PS3_GAME or /dev_hdd0/game/<dir>
    bool exists = false; // a PARAM.SFO was found (or is being made)
    bool changed = false;
    Sfo sfo;
};
Content s_now;
uint32_t s_exit_value = 0;
uint32_t s_disc_eject = 0, s_disc_insert = 0;

fs::path Pc(const std::string& console_path) { return Files_OnThePc(console_path); }

// A name the program gives for a folder of its own: no way out of /dev_hdd0/game, as the console's rules for
// these names have it (letters, digits, - and _; unsettled in detail)
bool GoodDir(const std::string& d)
{
    if (d.empty() || d.size() >= kDirRoom) return false;
    for (const char ch : d)
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')) return false;
    return true;
}
// Writes a text and its 0 into a place of the program of `room` bytes; longer texts are cut
void PutText(uint32_t address, const std::string& text, uint32_t room)
{
    if (room == 0) return;
    if (!Memory_Usable(address, room)) throw BadAddress();
    const size_t n = std::min<size_t>(text.size(), room - 1);
    std::memcpy(g_memory + address, text.data(), n);
    g_memory[address + n] = 0;
}
void PutSize(uint32_t address, int32_t size_kb)
{
    if (!address) return; // the size is optional
    if (!Memory_Usable(address, 12)) throw BadAddress();
    Write<int32_t>(address, kFreeKB);
    Write<int32_t>(address + 4, size_kb);
    Write<int32_t>(address + 8, 0); // what the system adds for its own files (unsettled)
}
int32_t SizeKB(const std::string& folder)
{
    uint64_t bytes = 0, files = 0;
    const fs::path front = Pc(folder), behind = Files_Behind(folder); // (the player's files of a game and the game's own)
    for (const fs::path& p : { front, behind == front ? fs::path() : behind })
    {
        std::error_code e;
        if (p.empty()) continue;
        for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, e), end; !e && it != end; it.increment(e))
        {
            if (++files > 200000) break; // a folder that big is counted no further
            std::error_code none;
            if (it->is_regular_file(e) && (p == front || !fs::exists(front / it->path().lexically_relative(p), none))) bytes += (it->file_size(e) + 1023) / 1024 * 1024;
        }
    }
    return int32_t(std::min<uint64_t>(bytes / 1024, 0x7FFFFFFF));
}
// Reads the PARAM.SFO of a folder (the console's path); false: none there. A damaged one counts as none, and is logged.
bool ReadSfo(const std::string& folder, Sfo& sfo)
{
    sfo = {};
    std::ifstream f(Pc(folder + "/PARAM.SFO"), std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> bytes;
    bytes.resize(kSfoMostBytes + 1);
    f.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()));
    bytes.resize(size_t(f.gcount()));
    std::string why;
    if (Sfo_Read(bytes.data(), bytes.size(), sfo, &why)) return true; // (a damaged one leaves sfo empty)
    Log("cellGame: " + folder + "/PARAM.SFO is damaged (" + why + ")");
    return false;
}
void Begin(uint32_t type, const std::string& dir)
{
    s_now = {};
    s_now.type = type;
    s_now.dir = dir;
    s_now.folder = type == kTypeDisc ? "/dev_bdvd/PS3_GAME" : "/dev_hdd0/game/" + dir;
    s_now.exists = ReadSfo(s_now.folder, s_now.sfo);
    s_now.step = Step::Checked;
}
bool Open() { return s_now.step == Step::Checked || s_now.step == Step::Made; }

uint32_t BootCheck(uint32_t type, uint32_t attributes, uint32_t size, uint32_t dir)
{
    const uint32_t booted = uint32_t(g_options.game_type);
    if (booted != kTypeDisc && booted != kTypeHdd) return kNoSuchFile; // a bare program, not started as a game (unsettled)
    if (!Memory_Usable(type, 4) || !Memory_Usable(attributes, 4) || !Memory_Usable(dir, kDirRoom)) return kBadAddress;
    Begin(booted, booted == kTypeHdd ? g_options.game_folder : std::string());
    if (!s_now.exists) return kBadFile; // a game without a readable PARAM.SFO (unsettled)
    Write<uint32_t>(type, booted);
    Write<uint32_t>(attributes, 0);
    PutSize(size, booted == kTypeDisc ? kNotCounted : SizeKB(s_now.folder));
    PutText(dir, s_now.dir, kDirRoom); // the disc has no folder name (unsettled)
    return kOk;
}
uint32_t DataCheck(uint32_t type, uint32_t dir, uint32_t size)
{
    std::string name;
    if (type == kTypeHdd || type == kTypeData)
    {
        name = ReadText(dir, kDirRoom);
        if (!GoodDir(name)) return kInvalid;
    }
    else if (type != kTypeDisc) return kInvalid;
    Begin(type, name);
    if (type == kTypeDisc && g_options.game_type != int(kTypeDisc)) s_now.exists = false;
    PutSize(size, !s_now.exists ? 0 : type == kTypeDisc ? kNotCounted : SizeKB(s_now.folder));
    return s_now.exists ? kOk : kNoneYet;
}
// The paths the program may use from now on; for data that doesn't exist (and wasn't made): empty (unsettled)
uint32_t ContentPermit(uint32_t content, uint32_t usrdir)
{
    if (!Open()) return kInvalid;
    if (!Memory_Usable(content, kPathRoom) || !Memory_Usable(usrdir, kPathRoom)) return kBadAddress;
    if (s_now.exists && s_now.changed)
    {
        std::string why;
        if (!SaveFile_Replace(Pc(s_now.folder + "/PARAM.SFO"), Sfo_Write(s_now.sfo), &why)) return Log("cellGame: PARAM.SFO: " + why), kIoError; // whole or not at all
    }
    PutText(content, s_now.exists ? s_now.folder : std::string(), kPathRoom);
    PutText(usrdir, s_now.exists ? s_now.folder + "/USRDIR" : std::string(), kPathRoom);
    s_now.step = Step::Permitted;
    return kOk;
}
// Makes the game data folder DataCheck found missing. Here at once in its place, with USRDIR, and the
// PARAM.SFO written at ContentPermit (the console uses a temporary folder first: unsettled).
uint32_t CreateGameData(uint32_t init, uint32_t content, uint32_t usrdir)
{
    if (s_now.step != Step::Checked || s_now.type != kTypeData || s_now.exists) return kInvalid;
    if (!Memory_Usable(init, 212) || !Memory_Usable(content, kPathRoom) || !Memory_Usable(usrdir, kPathRoom)) return kBadAddress;
    const std::string title = ReadText(init, 128), id = ReadText(init + 128, 10), version = ReadText(init + 140, 6);
    std::error_code e;
    fs::create_directories(Pc(s_now.folder + "/USRDIR"), e);
    if (e) return kIoError;
    s_now.sfo = {};
    s_now.sfo.SetText("CATEGORY", "GD", 4);
    s_now.sfo.SetNumber("PARENTAL_LEVEL", 0);
    s_now.sfo.SetText("TITLE", title, 128);
    s_now.sfo.SetText("TITLE_ID", id, 16);
    s_now.sfo.SetText("VERSION", version, 8);
    s_now.exists = s_now.changed = true;
    s_now.step = Step::Made;
    PutText(content, s_now.folder, kPathRoom);
    PutText(usrdir, s_now.folder + "/USRDIR", kPathRoom);
    return kOk;
}

// PARAM.SFO's keys for the ids of game.h. Titles: TITLE_00 to TITLE_16 in the order of the system's languages.
std::string TitleKey(uint32_t id)
{
    if (id >= 2 && id <= 18) return "TITLE_" + std::string(1, char('0' + (id - 2) / 10)) + char('0' + (id - 2) % 10);
    return {};
}
constexpr uint32_t kLanguage = 1; // English (US), as cellSysutil's language setting says (modules.cpp)
uint32_t GetParamString(uint32_t id, uint32_t to, uint32_t room)
{
    if (!Open() || !s_now.exists) return kInvalid;
    std::string v;
    if (id == 0 || id == 1 || TitleKey(id).size())
    {
        // a title in a language the game doesn't have is its default title (unsettled)
        const std::string key = id == 0 ? TitleKey(kLanguage + 2) : TitleKey(id);
        v = key.empty() ? std::string() : s_now.sfo.Text(key);
        if (v.empty()) v = s_now.sfo.Text("TITLE");
    }
    else if (id == 100) v = s_now.sfo.Text("TITLE_ID");
    else if (id == 101) v = s_now.sfo.Text("VERSION");
    else if (id == 105) v = s_now.sfo.Text("PS3_SYSTEM_VER");
    else if (id == 106) v = s_now.sfo.Text("APP_VER");
    else return kInvalid;
    PutText(to, v, room);
    return kOk;
}
uint32_t GetParamInt(uint32_t id, uint32_t to)
{
    if (!Open() || !s_now.exists) return kInvalid;
    const char* key = id == 102 ? "PARENTAL_LEVEL" : id == 103 ? "RESOLUTION" : id == 104 ? "SOUND_FORMAT" : nullptr;
    if (!key) return kInvalid;
    uint32_t v = 0;
    s_now.sfo.Number(key, v); // a number the game doesn't give is 0 (unsettled)
    Write<uint32_t>(to, v);
    return kOk;
}
// Only for game data: a new title while it is checked or made (the title ID and version stay). A game's own folder,
// asked for as if it were game data, keeps its PARAM.SFO as the player installed it (what a console answers: unsettled).
uint32_t SetParamString(uint32_t id, uint32_t text)
{
    if (!Open() || !s_now.exists || s_now.type != kTypeData || s_now.sfo.Text("CATEGORY") != "GD") return kInvalid;
    const std::string key = id == 0 || id == 1 ? std::string("TITLE") : TitleKey(id);
    if (key.empty()) return kInvalid;
    s_now.sfo.SetText(key, ReadText(text, 127), 128);
    s_now.changed = true;
    return kOk;
}
uint32_t GetSizeKB(uint32_t to)
{
    if (!Open() || !s_now.exists) return kInvalid;
    Write<int32_t>(to, s_now.type == kTypeDisc ? kNotCounted : SizeKB(s_now.folder));
    return kOk;
}
// Only game data goes: never the game that runs, never another installed game (each may hold the player's saves)
uint32_t DeleteGameData(uint32_t dir)
{
    const std::string name = ReadText(dir, kDirRoom);
    if (!GoodDir(name)) return kInvalid;
    const std::string folder = "/dev_hdd0/game/" + name;
    const fs::path p = Pc(folder);
    std::error_code e;
    if (p.empty() || !fs::is_directory(p, e)) return kNoSuchFile;
    if (g_options.game_type == int(kTypeHdd))
    {
        // The folders are compared, not their names: for Windows "testhdd01" is the folder "TESTHDD01" too, and a
        // link has a name of its own. If the PC can't tell, it counts as the game that runs.
        const bool running = fs::equivalent(p, Pc("/dev_hdd0/game/" + g_options.game_folder), e);
        if (running || e) return kNotAllowed;
    }
    // What isn't known to be game data stays: a game (CATEGORY "HG"), and a folder without a readable PARAM.SFO.
    // (What a console answers for these: unsettled.)
    Sfo sfo;
    if (!ReadSfo(folder, sfo) || sfo.Text("CATEGORY") != "GD")
    {
        Log("cellGame: " + folder + " is not deleted, it isn't known to be game data");
        return kNotAllowed;
    }
    fs::remove_all(p, e);
    if (s_now.folder == folder) s_now = {};
    return e ? kIoError : kOk;
}
// No dialog here: the player sees the sentence in the log, and the game goes on as after the dialog
uint32_t ContentErrorDialog(uint32_t type, uint32_t need_kb, uint32_t dir)
{
    Log("cellGame: the game reports a problem with its data (type " + std::to_string(int32_t(type)) + ", " + std::to_string(int32_t(need_kb)) +
        " KB more needed" + (dir ? ", folder " + ReadText(dir, kDirRoom) : std::string()) + ")");
    return kOk;
}

uint32_t BootGameInfo(uint32_t type, uint32_t dir, uint32_t value)
{
    const uint32_t booted = g_options.game_type == int(kTypeDisc) || g_options.game_type == int(kTypeHdd) ? uint32_t(g_options.game_type) : kTypeNone;
    if (!Memory_Usable(type, 4) || !Memory_Usable(dir, kDirRoom) || (value && !Memory_Usable(value, 4))) return kBadAddress;
    Write<uint32_t>(type, booted);
    PutText(dir, booted == kTypeHdd ? g_options.game_folder : std::string(), kDirRoom);
    if (value) Write<uint32_t>(value, 0); // nothing came before this game
    return kOk;
}
uint32_t SetExitParam(uint32_t value)
{
    s_exit_value = value;
    return kOk;
}

// cellSysutil's text settings: the player's names (unsettled: what a console calls a new user)
uint32_t SystemText(uint32_t id, uint32_t to, uint32_t room)
{
    if (id != 0x0113 && id != 0x0131) return kInvalid; // NICKNAME, CURRENT_USERNAME
    if (room == 0) return kInvalid;
    PutText(to, "Player", room);
    return kOk;
}
// A folder of its own for each game, for things it can make again: what lies there stays until the game asks for another one.
// (sysutil/cache.h: a name of 32 letters, then room for the path)
constexpr uint32_t kCacheCleared = 0, kCacheKept = 1, kCacheBad = 0x8002BC03, kCacheNone = 0x8002BC04, kCacheFailed = 0x8002BC02;
std::string s_cache;
uint32_t CacheMount(uint32_t at)
{
    if (!Memory_Usable(at, 32 + 1055)) return kCacheBad;
    std::string name = ReadText(at, kDirRoom);
    if (name.empty()) name = "CACHE"; // (the one of this program: unsettled)
    if (!GoodDir(name)) return kCacheBad;
    const std::string folder = "/dev_hdd1/caches/" + name;
    const fs::path p = Pc(folder);
    std::error_code e;
    const bool there = !p.empty() && fs::is_directory(p, e);
    if (p.empty() || (!there && !fs::create_directories(p, e))) return Log("no place for the game's cache"), kCacheFailed;
    s_cache = folder;
    PutText(at + 32, folder, 1055);
    return there ? kCacheKept : kCacheCleared;
}
uint32_t CacheClear()
{
    if (s_cache.empty()) return kCacheNone;
    std::error_code e;
    for (fs::directory_iterator it(Pc(s_cache), e), end; !e && it != end; it.increment(e))
    {
        std::error_code none;
        fs::remove_all(it->path(), none);
    }
    return e ? kCacheFailed : kOk;
}
// The disc never changes here: the callbacks are kept, never called
uint32_t DiscCallbacks(uint32_t eject, uint32_t insert)
{
    s_disc_eject = eject, s_disc_insert = insert;
    return kOk;
}
uint32_t NoDiscCallbacks()
{
    s_disc_eject = s_disc_insert = 0;
    return kOk;
}
} // namespace

void Game_Start()
{
    s_now = {};
    s_exit_value = 0;
    s_disc_eject = s_disc_insert = 0;
    s_cache.clear();
    AddLibrary({ { "cellSysutil", 0x1E7BFF94, LV2_CALL(CacheMount) }, { "cellSysutil", 0x744C1544, LV2_CALL(CacheClear) },
                 { "cellSysutil", 0xDFDD302E, LV2_CALL(DiscCallbacks) }, { "cellSysutil", 0xEDC34E1A, LV2_CALL(NoDiscCallbacks) } });
    AddLibrary({ { "cellGame", 0xF52639EA, LV2_CALL(BootCheck) }, { "cellGame", 0xDB9819F3, LV2_CALL(DataCheck) },
                 { "cellGame", 0x70ACEC67, LV2_CALL(ContentPermit) }, { "cellGame", 0x42A2E133, LV2_CALL(CreateGameData) },
                 { "cellGame", 0x3A5D726A, LV2_CALL(GetParamString) }, { "cellGame", 0xB7A45CAF, LV2_CALL(GetParamInt) },
                 { "cellGame", 0xDAA5CD20, LV2_CALL(SetParamString) }, { "cellGame", 0xEF9D42D5, LV2_CALL(GetSizeKB) },
                 { "cellGame", 0xB367C6E3, LV2_CALL(DeleteGameData) }, { "cellGame", 0xB0A1F8C6, LV2_CALL(ContentErrorDialog) },
                 { "cellGameExec", 0xF6ACD0BC, LV2_CALL(BootGameInfo) }, { "cellGameExec", 0x38579EC9, LV2_CALL(SetExitParam) },
                 { "cellSysutil", 0x938013A0, LV2_CALL(SystemText) }, { "cellSysutil", 0xF8115D69, LV2_CALL(DiscCallbacks) },
                 { "cellSysutil", 0x21FC0C71, LV2_CALL(NoDiscCallbacks) } });
}
} // namespace ps3::lv2
