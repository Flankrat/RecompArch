// SPDX-License-Identifier: GPL-3.0-or-later
// Encrypted games at install (locked_games.h): which file is whose, its ID, and the readable copy.
#include "locked_games.h"

#ifdef __ANDROID__   // (the app plays none of these consoles yet)
bool LockedGame_Is(const std::filesystem::path&) { return false; }
bool LockedGame_NeedsKey(const std::filesystem::path&, PlayerKey&) { return false; }
std::vector<std::string> LockedGame_Endings() { return {}; }
bool LockedGame_Read(const std::filesystem::path&, uint64_t, RomInfo&, std::string& error) { return error = "this app can't install such games yet", false; }
bool LockedGame_FindTitle(const std::filesystem::path&, const std::string&, const std::filesystem::path&, RomInfo&, InstallProgress&, std::string&) { return false; }
bool LockedGame_Unlock(const std::filesystem::path&, const RomInfo&, const std::filesystem::path&, std::string&, InstallProgress&, std::string& error)
{
    return error = "this app can't install such games yet", false;
}
#else

#include "../disc/disc_image.h"
#include "../platform/utf8_text.h"
#include "../vita/vita_package.h"
#include "file_names.h"
#include "game_licence.h"
#include "n3ds_plain.h"
#include "player_key.h"
#include "player_key_named.h"
#include "ps3_plain.h"
#include "psp_npdrm.h"
#include "psp_plain.h"
#include "rom_parts.h"
#include "rom_sets.h"
#include "room.h"
#include "unbuffered.h"
#include "vita_plain.h"
#include "wiiu_plain.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
using Bytes = std::vector<uint8_t>;
constexpr uint64_t kProgramMost = 256ull << 20;    // one program file; no console here has as much memory
constexpr uint64_t kBluRayMost = 64ull << 30;      // a PlayStation 3 disc holds 50 GB
constexpr uint64_t kCardMost = 8ull << 30;         // the largest 3DS card holds 4 GB
constexpr size_t kMostFiles = 100000;

std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
std::string Lower(std::string s)
{
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
std::string NameOf(const fs::path& file) { return Lower(Utf8(file.filename())); }
std::string EndingOf(const fs::path& file) { return Lower(Utf8(file.extension())); }

const RomConsole* Row(const char* console)
{
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (!std::strcmp(c->console, console)) return c;
    return nullptr;
}

Bytes StartOf(const fs::path& file, size_t size)
{
    Bytes b(size);
    std::ifstream f(file, std::ios::binary);
    f.read((char*)b.data(), (std::streamsize)size);
    b.resize(f.bad() || f.gcount() < 0 ? 0 : (size_t)f.gcount());
    return b;
}
// The whole file, if it has no more than `most` bytes. (Some are a key or a licence, so no buffer that nobody wipes is between)
bool Whole(const fs::path& file, uint64_t most, Bytes& out)
{
    out.clear();
    std::error_code ec;
    const uint64_t size = fs::file_size(file, ec);
    std::ifstream f;
    OpenUnbuffered(f, file);
    if (ec || !f || size > most) return false;
    out.resize((size_t)size);
    return size == 0 || (bool)f.read((char*)out.data(), (std::streamsize)size);
}
bool Starts(const Bytes& b, size_t at, const char* text, size_t size) { return b.size() >= at + size && !std::memcmp(b.data() + at, text, size); }
bool IsPs3Self(const Bytes& b) { return Starts(b, 0, "SCE\0\0\0\0\2", 8); }
bool IsPs3Elf(const Bytes& b) { return Starts(b, 0, "\x7F" "ELF\x02\x02", 6) && Starts(b, 18, "\0\x15", 2); }

// The ID of a game that isn't read whole for it (an image has up to 50 GB): its size, its start and end, and pieces spread over it
bool QuickId(const RomConsole& row, const fs::path& file, uint64_t title, std::string& id, std::string& error)
{
    std::error_code ec;
    const uint64_t size = fs::file_size(file, ec);
    std::ifstream f(file, std::ios::binary);
    RomCrc32 sum;
    sum.Add(std::format("{}\n", size));
    if (title) sum.Add(std::format("{:016X}\n", title));
    Bytes piece;
    const auto add = [&](uint64_t at, uint64_t most) {
        piece.resize((size_t)std::min(most, size - at));
        if (!f.seekg((std::streamoff)at) || !f.read((char*)piece.data(), (std::streamsize)piece.size())) return false;
        sum.Add(piece.data(), piece.size());
        return true;
    };
    bool good = !ec && f && size && add(0, 1u << 20);
    for (uint64_t i = 1; good && size > (1u << 20) && i <= 64; i++) good = add((size - 4096) / 64 * i, 4096);
    if (!good) return error = "the file can't be read", false;
    id = row.idPrefix + sum.Text();
    return true;
}
bool ReadFile(const RomConsole& row, const fs::path& file, uint64_t title, RomInfo& out, std::string& error)
{
    out = {};
    out.console = &row;
    if (!QuickId(row, file, title, out.id, error)) return false;
    Rom_NameOf(file, out);
    if (out.title.empty()) out.title = out.id;
    return true;
}

// A name for the hub's lists: one line
std::string OneLine(std::string s)
{
    for (char& c : s)
        if ((unsigned char)c < 0x20) c = ' ';
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    return s;
}
// The game's name in its param.sfo
std::string SfoTitle(const fs::path& sfo)
{
    Bytes b;
    return Whole(sfo, 1u << 20, b) ? OneLine(vita::SfoText({ b.data(), b.size() }, "TITLE")) : std::string();
}

// A named key file's values for one install, wiped however it ends
struct Keys
{
    NamedKeys values;
    bool tried = false, have = false;
    bool Load(PlayerKey which)
    {
        if (tried) return have;
        tried = true;
        KeyBytes stored;
        std::string text, why;
        have = PlayerKey_Load(which, stored);
        // (by address: from two iterators over bytes, Microsoft's library makes a string beside it first, which nobody overwrites)
        text.assign((const char*)stored.data(), stored.size());
        PlayerKey_Wipe(stored.data(), stored.size());
        have = have && PlayerKey_ParseNamed(text, values, why);
        PlayerKey_Wipe(text.data(), text.size());
        return have;
    }
    Keys() = default;
    Keys(const Keys&) = delete;
    Keys& operator=(const Keys&) = delete;
    ~Keys() { PlayerKey_WipeNamed(values); }
};

struct Job
{
    const fs::path& file;
    const RomInfo& rom;
    const fs::path& to;
    std::string& marker;
    InstallProgress& progress;
    std::string& error;

    bool Fail(const std::string& why) const { return error = why, false; }
    bool Ask(InstallNeeds what, const std::string& text) const
    {
        progress.question = { what, text, {} };
        return Fail(text);
    }
    bool Copy(RomSet& set, uint64_t most = kInstallMaxBytes) const
    {
        set.most = most;   // (asked here by the sizes that are known, and again for each file that is made)
        if (!Install_RoomFor(to, set.Bytes(), error, most)) return false;
        progress.done = 0;
        progress.total = set.Bytes();
        return RomSet_Copy(set, to, marker, &progress.done, &progress.cancel, error);
    }
};

// ---- PlayStation 3 ------------------------------------------------------------------------------------------------------

bool Ps3Mine(const fs::path& file)
{
    const std::string name = NameOf(file), ending = EndingOf(file);
    if (ending == ".iso")   // (a disc's programs are encrypted, whether the image is or not)
        return PlayerKey_Supported() && Starts(StartOf(file, 0x80C), 0x800, "PlayStation3", 12);
    if (name != "eboot.bin" && ending != ".self") return false;
    const Bytes start = StartOf(file, 64);
    if (IsPs3Elf(start)) return true;
    if (!IsPs3Self(start)) return false;
    Bytes all;
    return PlayerKey_Supported() || (Whole(file, kProgramMost, all) && Ps3Plain_Kind(all) == Ps3FileKind::FakeSelf);
}

// The player's licence or disc key, if one lies among the game's own files. It is used from there, but never goes into the install
// (game_licence.h, rule 5), and doesn't count for the game's ID: the game is the same one before and after it is put there
bool IsPs3Licence(const std::string& path, uint64_t size)
{
    const std::string name = Lower(path.substr(path.rfind('/') + 1));
    return name.ends_with(".rap") || name.ends_with(".rif") || name.ends_with(".dkey") || (name == "act.dat" && size >= 0x810 && size <= 0x4000);
}

// set: the game's files. A program in USRDIR brings its game's folder along, any other is a game of one file
bool Ps3ReadSet(const RomConsole& row, const fs::path& file, uint64_t title, RomInfo& out, RomSet* set, std::string& error)
{
    if (EndingOf(file) == ".iso") return ReadFile(row, file, title, out, error);
    std::error_code ec;
    const fs::path full = fs::absolute(file, ec), game = full.parent_path().parent_path();
    if (NameOf(full.parent_path()) != "usrdir" || NameOf(file) != "eboot.bin")
    {
        if (!ReadFile(row, file, title, out, error)) return false;
        if (set)
        {
            set->main = "folder/" + Utf8(file.filename());
            set->files = { { file, set->main, fs::file_size(file, ec) } };
        }
        return true;
    }
    Bytes program;
    if (!Whole(file, kProgramMost, program)) return error = "the file can't be read", false;
    RomCrc32 crc;
    crc.Add(program.data(), program.size());
    const bool disc = NameOf(game) == "ps3_game";
    std::string name = SfoTitle(game / "PARAM.SFO");
    if (name.empty() && disc)
    {
        RomInfo folder;
        Rom_NameOf(game.parent_path().filename() += ".x", folder);
        name = folder.title;
    }
    if (!RomSet_ReadFolder(row, full, 2, ~crc.value, name, out, set, error, [](const fs::path& f, uint64_t size) { return IsPs3Licence(Utf8(f.filename()), size); })) return false;
    if (set && disc)   // (the console has a disc's files as PS3_GAME/...)
    {
        const std::string from = "folder/", to = "folder/PS3_GAME/";
        for (RomSet::File& f : set->files) f.to = to + f.to.substr(from.size());
        set->main = to + set->main.substr(from.size());
    }
    return true;
}
bool Ps3Read(const RomConsole& row, const fs::path& file, uint64_t title, RomInfo& out, std::string& error) { return Ps3ReadSet(row, file, title, out, nullptr, error); }

// One game's programs, with the key file and the licence it may need
struct Ps3Programs
{
    const Job& job;
    fs::path picked;
    Keys keys;
    Ps3Licence licence;
    explicit Ps3Programs(const Job& j, fs::path p) : job(j), picked(std::move(p)) {}
    ~Ps3Programs() { Ps3Plain_WipeLicence(licence); }

    bool FindLicence(const std::string& id)
    {
        if (licence.kind != Ps3Licence::Kind::None && licence.contentId == id) return true;
        const fs::path& given = job.progress.answers.licence;
        if (Ps3Plain_FindLicence(Utf8(given.empty() ? picked : given), id, licence)) return true;
        if (!given.empty()) return job.Fail(kGameLicenceRefused);
        return job.Ask(InstallNeeds::Licence, "This PS3 game (" + job.rom.title + ") needs its licence file (.rap or .rif). Choose it; it is used once, to "
                                              "install the game, and isn't kept.");
    }
    // main: the program the game starts with, which has to be one
    bool Open(const Bytes& file, const std::string& name, bool main, Bytes& plain)
    {
        const Ps3FileKind kind = Ps3Plain_Kind(file);
        if (kind == Ps3FileKind::Other)
        {
            if (main) return job.Fail("the game's program " + name + " is damaged, or it isn't a PlayStation 3 game's");
            plain = file;   // (something else with the same first bytes: copied as it is)
            return true;
        }
        if (kind == Ps3FileKind::Self || kind == Ps3FileKind::NpdrmSelf)
        {
            if (!keys.Load(PlayerKey::Ps3)) return job.Fail(PlayerKey_NeededError(PlayerKey::Ps3, "This PS3 game"));
            if (Ps3Plain_NeedsLicence(file) && !FindLicence(Ps3Plain_ContentId(file))) return false;
        }
        std::vector<std::string> missing;
        const Ps3Decrypt r = Ps3Plain_Decrypt(file, keys.values, licence, plain, missing);
        return r == Ps3Decrypt::Ok || job.Fail(Ps3Plain_DecryptMessage(r, missing));
    }
};

// A locked disc image, read through the disc's key where a sector is locked
struct Ps3Disc final : DiscSource
{
    std::unique_ptr<DiscSource> in;
    std::vector<Ps3DiscRegion> regions;
    std::vector<uint8_t> key;
    ~Ps3Disc() override { PlayerKey_Wipe(key.data(), key.size()); }
    DiscMedium medium() const override { return in->medium(); }
    const std::vector<DiscTrack>& tracks() const override { return in->tracks(); }
    const std::vector<DiscSession>& sessions() const override { return in->sessions(); }
    uint64_t sectors() const override { return in->sectors(); }
    bool read_raw(uint64_t sector, uint8_t out[2352]) override { return in->read_raw(sector, out); }
    bool read_data(uint64_t sector, uint32_t count, void* out) override
    {
        if (!in->read_data(sector, count, out)) return false;
        for (uint32_t i = 0; !key.empty() && i < count; i++)
            if (Ps3Disc_IsLockedSector(regions, (uint32_t)(sector + i)) && !Ps3Disc_DecryptSector(key, (uint32_t)(sector + i), (uint8_t*)out + i * 2048ull)) return false;
        return true;
    }
    bool subheader(uint64_t sector, uint8_t out[8]) override { return in->subheader(sector, out); }
    bool subq(uint64_t sector, uint8_t out[12]) override { return in->subq(sector, out); }
    bool subcode(uint64_t sector, uint8_t out[96]) override { return in->subcode(sector, out); }
};

struct DiscEntry
{
    std::string path;                                   // "PS3_GAME/USRDIR/EBOOT.BIN"
    std::vector<std::pair<uint64_t, uint32_t>> parts;   // sector and bytes; a file over 4 GB has several
    uint64_t size = 0;
};
// A name in the second list of names (Joliet: 16 bits a letter, big end first), as UTF-8; "" if it is damaged
std::string WideName(const uint8_t* p, size_t size)
{
    std::string out;
    for (size_t i = 0; i + 1 < size; i += 2)
    {
        uint32_t c = p[i] << 8 | p[i + 1];
        if (c >= 0xD800 && c < 0xE000)
        {
            const uint32_t low = i + 3 < size ? p[i + 2] << 8 | p[i + 3] : 0;
            if (c >= 0xDC00 || low < 0xDC00 || low >= 0xE000) return {};
            c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
            i += 2;
        }
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) out += { (char)(0xC0 | c >> 6), (char)(0x80 | (c & 63)) };
        else if (c < 0x10000) out += { (char)(0xE0 | c >> 12), (char)(0x80 | (c >> 6 & 63)), (char)(0x80 | (c & 63)) };
        else out += { (char)(0xF0 | c >> 18), (char)(0x80 | (c >> 12 & 63)), (char)(0x80 | (c >> 6 & 63)), (char)(0x80 | (c & 63)) };
    }
    return out;
}
// The files in the disc's PS3_GAME folder (ECMA-119; the long names where the disc has them). Everything in the lists is checked
bool ListPs3Game(DiscSource& disc, std::vector<DiscEntry>& out, const std::atomic<bool>& cancel, std::string& error)
{
    const auto le32 = [](const uint8_t* p) { return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; };
    const auto damaged = [&] { return error = "this disc's list of files can't be read: its image is damaged or cut off", false; };
    struct Folder { uint64_t sector; uint32_t size; std::string path; int depth; };
    std::vector<Folder> todo;
    bool wide = false;
    uint8_t s[2048];
    for (uint64_t n = 16; n < 32 && disc.read_data(n, 1, s) && !std::memcmp(s + 1, "CD001", 5) && s[0] != 255; n++)
    {
        const bool joliet = s[0] == 2 && s[88] == '%' && s[89] == '/' && (s[90] == '@' || s[90] == 'C' || s[90] == 'E');
        if (s[0] != 1 && !joliet) continue;
        todo = { { le32(s + 158), le32(s + 166), "", 0 } };
        if ((wide = joliet)) break;
    }
    if (todo.empty()) return damaged();
    std::set<uint64_t> been;
    std::set<std::string> names;   // (upper and lower case count as one, as they do for Windows)
    uint64_t lists = 0, files = 0;   // bytes of all folders' lists, and of all files
    while (!todo.empty())
    {
        const Folder at = todo.back();
        todo.pop_back();
        if (at.depth > 16 || (lists += at.size) > (64u << 20) || !been.insert(at.sector).second) return damaged();   // (lists may overlap)
        bool more = false;   // the last file goes on in the next entry
        for (uint32_t n = 0; n < (at.size + 2047ull) / 2048; n++)
        {
            if (cancel) return error = "canceled", false;
            if (!disc.read_data(at.sector + n, 1, s)) return damaged();
            for (size_t i = 0; i + 33 < 2048 && s[i];)
            {
                const uint8_t* r = s + i;
                const size_t length = r[0], text = r[32];
                if (length < 34 || i + length > 2048 || 33 + text > length) return damaged();
                i += length;
                if (text == 1 && r[33] < 2) continue;
                std::string name = wide ? WideName(r + 33, text) : std::string((const char*)r + 33, text);
                name.resize(std::min(name.size(), name.find(';')));
                if (!name.empty() && name.back() == '.') name.pop_back();
                const bool folder = r[25] & 2, goes_on = r[25] & 0x80;
                const uint64_t sector = uint64_t(le32(r + 2)) + r[1];
                const uint32_t size = le32(r + 10);
                if (at.depth == 0 && (!folder || Lower(name) != "ps3_game")) continue;
                // (without the long names they are plain bytes, and one that isn't UTF-8 can't be a file's name here)
                if (!FileName_IsPlain(name) || !Utf8_IsValid(name) || r[26] || r[27] || sector + (size + 2047ull) / 2048 > disc.sectors()) return damaged();
                // (several names may stand for the same bytes: together they can't have more than the disc)
                if (!folder && (files += size) > disc.sectors() * 2048) return damaged();
                const std::string path = at.depth == 0 ? "PS3_GAME" : at.path + "/" + name;
                if (more)
                {
                    DiscEntry& f = out.back();
                    if (folder || f.path != path || f.size % 2048) return damaged();
                    f.parts.push_back({ sector, size });
                    f.size += size;
                }
                else
                {
                    if (!names.insert(Lower(path)).second || names.size() > kMostFiles || path.size() > 1024) return damaged();
                    if (folder) todo.push_back({ sector, size, path, at.depth + 1 });
                    else out.push_back({ path, { { sector, size } }, size });
                }
                more = goes_on && !folder;
            }
        }
        if (more) return damaged();
    }
    return true;
}
bool ReadEntry(DiscSource& disc, const DiscEntry& f, const std::function<bool(const uint8_t*, size_t)>& write, std::string& error)
{
    Bytes piece(128 * 2048);
    for (const auto& [sector, size] : f.parts)
        for (uint64_t at = 0; at < size;)
        {
            const uint32_t n = (uint32_t)std::min<uint64_t>(piece.size(), size - at);
            if (!disc.read_data(sector + at / 2048, (n + 2047) / 2048, piece.data())) return error = "the disc's image is damaged: " + f.path + " can't be read", false;
            if (!write(piece.data(), n)) return false;
            at += n;
        }
    return true;
}

bool Ps3UnlockDisc(const Job& job)
{
    Ps3Disc disc;
    std::string why;
    disc.in = DiscImage_Open(job.file, &why);
    if (!disc.in) return job.Fail(why);
    std::vector<DiscEntry> list;
    if (!ListPs3Game(disc, list, job.progress.cancel, job.error)) return false;
    RomSet set;
    std::map<std::string, const DiscEntry*> entries;
    for (const DiscEntry& e : list)
    {
        if (IsPs3Licence(e.path, e.size)) continue;
        const std::string to = "folder/" + e.path;
        set.files.push_back({ job.file, to, e.size, true });
        entries[to] = &e;
        if (Lower(e.path) == "ps3_game/usrdir/eboot.bin") set.main = to;
    }
    if (set.main.empty()) return job.Fail("this PlayStation 3 disc has no program to start");
    const DiscEntry& main = *entries[set.main];
    uint8_t first[2048];
    if (main.size < 64 || main.size > kProgramMost || !disc.read_data(main.parts[0].first, 1, first)) return job.Fail("the disc's program can't be read: its image is damaged or cut off");
    if (std::memcmp(first, "SCE\0", 4) && std::memcmp(first, "\x7F" "ELF", 4))
    {
        // still locked with the disc's own key: beside the image under the same name, else the player is asked
        uint8_t zero[2048];
        if (!disc.read_data(0, 1, zero)) return job.Fail("the disc's image can't be read");
        disc.regions = Ps3Disc_Regions(zero, sizeof(zero));
        const uint32_t sector = (uint32_t)main.parts[0].first;
        if (!Ps3Disc_IsLockedSector(disc.regions, sector)) return job.Fail("the disc's program is damaged");
        const fs::path& given = job.progress.answers.discKey;
        std::vector<fs::path> places;
        if (!given.empty()) places = { given };
        else
            for (const char* e : { ".dkey", ".key" }) places.push_back(fs::path(job.file).replace_extension(e));
        for (const fs::path& p : places)
        {
            Bytes text;
            std::vector<uint8_t> key;
            if (Whole(p, 256, text) && Ps3Disc_KeyFromFile(text, key) && Ps3Disc_KeyOpens(key, sector, first, (const uint8_t*)"SCE\0", 4)) disc.key = key;
            PlayerKey_Wipe(text.data(), text.size());
            PlayerKey_Wipe(key.data(), key.size());
            if (!disc.key.empty()) break;
        }
        if (disc.key.empty())
            return job.Ask(InstallNeeds::DiscKey, std::string(given.empty() ? "" : "That disc key doesn't open this disc image. ") +
                                                      "This PS3 disc image needs its own disc key: choose its key file (16 bytes, or 32 hex digits). It is used "
                                                      "once, to install the game, and isn't kept.");
    }
    Ps3Programs programs(job, job.file);
    const auto whole = [&](const DiscEntry& e, Bytes& b, std::string& error) {
        b.clear();
        b.reserve((size_t)e.size);
        return ReadEntry(disc, e, [&](const uint8_t* p, size_t n) { return b.insert(b.end(), p, p + n), true; }, error);
    };
    // (the main program before anything is written: a missing key or licence is told at once)
    Bytes file, plain;
    if (!whole(main, file, job.error) || !programs.Open(file, main.path, true, plain)) return false;
    set.read = [&](const RomSet::File& f, const std::function<bool(const uint8_t*, size_t)>& write, std::string& error) {
        const DiscEntry& e = *entries[f.to];
        if (&e == &main) return write(plain.data(), plain.size());
        uint8_t start[2048];
        const bool program = e.size >= 64 && e.size <= kProgramMost && disc.read_data(e.parts[0].first, 1, start) && !std::memcmp(start, "SCE\0\0\0\0\2", 8);
        if (!program) return ReadEntry(disc, e, write, error);
        Bytes b, p;
        return whole(e, b, error) && programs.Open(b, e.path, false, p) && write(p.data(), p.size());
    };
    return job.Copy(set, kBluRayMost);
}

bool Ps3Unlock(const Job& job)
{
    if (EndingOf(job.file) == ".iso") return Ps3UnlockDisc(job);
    RomSet set;
    RomInfo info;
    if (!Ps3ReadSet(*job.rom.console, job.file, 0, info, &set, job.error)) return false;
    std::error_code ec;
    const fs::path full = fs::absolute(job.file, ec);
    // (a game in a folder has its licence there, even if that is all there is beside the program)
    Ps3Programs programs(job, NameOf(full) == "eboot.bin" && NameOf(full.parent_path()) == "usrdir" ? full.parent_path().parent_path() : full);
    Bytes file, plain;
    if (!Whole(job.file, kProgramMost, file)) return job.Fail("the file can't be read");
    if (!programs.Open(file, Utf8(job.file.filename()), true, plain)) return false;
    for (RomSet::File& f : set.files) f.made = f.to == set.main || (f.size >= 64 && f.size <= kProgramMost && IsPs3Self(StartOf(f.from, 8)));
    std::stable_partition(set.files.begin(), set.files.end(), [](const RomSet::File& f) { return f.made; });   // (before the gigabytes of data)
    set.read = [&](const RomSet::File& f, const std::function<bool(const uint8_t*, size_t)>& write, std::string& error) {
        if (f.to == set.main) return write(plain.data(), plain.size());
        Bytes b, p;
        if (!Whole(f.from, kProgramMost, b)) return error = "the file " + Utf8(f.from.filename()) + " can't be read", false;
        return programs.Open(b, Utf8(f.from.filename()), false, p) && write(p.data(), p.size());
    };
    return job.Copy(set, kBluRayMost);
}

// ---- Vita: the family takes one .vpk, a zip; the game becomes one with readable programs ------------------------------------

// Of an encrypted game all of it is in memory while it is installed. (Homebrew isn't: its row takes larger files)
constexpr uint64_t kVitaLocked = 64u << 20;

bool VitaMine(const fs::path& file)
{
    Bytes b;
    std::error_code ec;
    if (EndingOf(file) == ".vpk")
        return PlayerKey_Supported() && Whole(file, kVitaLocked, b) && vita::LookAtPackage({ b.data(), b.size() }) == vita::PackageKind::Encrypted;
    if (NameOf(file) != "eboot.bin" || !Starts(StartOf(file, 8), 0, "SCE\0\3\0\0\0", 8) || !fs::is_directory(fs::absolute(file, ec).parent_path() / "sce_sys", ec)) return false;
    return PlayerKey_Supported() || (Whole(file, kProgramMost, b) && !VitaPlain_IsEncrypted(b));
}
// The same as IsPs3Licence, by what is in the file: the console calls a licence work.bin, and it lies in the game's own folder
bool IsVitaLicence(const Bytes& b)
{
    const std::string id = kVitaLicence.content_id(b);   // "XX0000-TEST00001_00-0000000000000001"
    return b.size() >= kVitaLicence.size_min && b.size() <= kVitaLicence.size_max && id.size() == 36 && id[6] == '-' && id[16] == '_' && id[19] == '-';
}
bool IsVitaLicenceFile(const fs::path& file, uint64_t size)
{
    Bytes b;
    const bool is = size >= kVitaLicence.size_min && size <= kVitaLicence.size_max && Whole(file, kVitaLicence.size_max, b) && IsVitaLicence(b);
    PlayerKey_Wipe(b.data(), b.size());
    return is;
}
bool VitaReadSet(const RomConsole& row, const fs::path& file, uint64_t title, RomInfo& out, RomSet* set, std::string& error)
{
    if (EndingOf(file) == ".vpk") return ReadFile(row, file, title, out, error);
    Bytes program;
    std::error_code ec;
    if (!Whole(file, kProgramMost, program)) return error = "the file can't be read", false;
    RomCrc32 crc;
    crc.Add(program.data(), program.size());
    return RomSet_ReadFolder(row, file, 1, ~crc.value, SfoTitle(fs::absolute(file, ec).parent_path() / "sce_sys" / "param.sfo"), out, set, error, IsVitaLicenceFile);
}
bool VitaRead(const RomConsole& row, const fs::path& file, uint64_t title, RomInfo& out, std::string& error) { return VitaReadSet(row, file, title, out, nullptr, error); }

struct ZipFile
{
    std::string name;
    uint32_t flags = 0, how = 0, crc = 0, size = 0;   // how: 0 as it is, 8 packed
    Bytes data;                                       // as it lies in the zip
};
bool ReadZip(vita::Bytes zip, std::vector<ZipFile>& out)
{
    size_t end = zip.size < 22 ? 0 : zip.size - 22;
    const size_t lowest = end > 65535 ? end - 65535 : 0;
    while (zip.At(end, 4) != 0x06054B50)
        if (end-- <= lowest) return false;
    size_t at = zip.At(end + 16, 4);
    uint64_t all = 0;
    for (uint32_t n = zip.At(end + 10, 2); n--;)
    {
        if (zip.At(at, 4) != 0x02014B50) return false;
        ZipFile f;
        f.flags = zip.At(at + 8, 2), f.how = zip.At(at + 10, 2), f.crc = zip.At(at + 16, 4), f.size = zip.At(at + 24, 4);
        const uint32_t packed = zip.At(at + 20, 4), length = zip.At(at + 28, 2), local = zip.At(at + 42, 4);
        const vita::Bytes text = zip.From(at + 46, length);
        const vita::Bytes body = zip.From((size_t)local + 30 + zip.At((size_t)local + 26, 2) + zip.At((size_t)local + 28, 2), packed);
        // (several entries may name the same bytes: together they can't be more than the zip itself has)
        if (!text.data || (packed && !body.data) || (f.flags & 1) || (f.how != 0 && f.how != 8) || zip.At(local, 4) != 0x04034B50 || (all += packed) > zip.size) return false;
        f.name.assign((const char*)text.data, length);
        if (packed) f.data.assign(body.data, body.data + body.size);
        out.push_back(std::move(f));
        at += 46 + (size_t)length + zip.At(at + 30, 2) + zip.At(at + 32, 2);
    }
    return true;
}
Bytes WriteZip(const std::vector<ZipFile>& files)
{
    Bytes out, list;
    const auto put = [](Bytes& b, uint32_t v, int bytes) { for (int i = 0; i < bytes; i++) b.push_back((uint8_t)(v >> 8 * i)); };
    for (const ZipFile& f : files)
    {
        const uint32_t at = (uint32_t)out.size();
        const auto facts = [&](Bytes& b) {   // the part both headers have
            put(b, 20, 2), put(b, f.flags & 0x800, 2), put(b, f.how, 2), put(b, 0, 2), put(b, 0x21, 2);   // (no time; 1 January 1980)
            put(b, f.crc, 4), put(b, (uint32_t)f.data.size(), 4), put(b, f.size, 4), put(b, (uint32_t)f.name.size(), 2), put(b, 0, 2);
        };
        put(out, 0x04034B50, 4), facts(out);
        out.insert(out.end(), f.name.begin(), f.name.end());
        out.insert(out.end(), f.data.begin(), f.data.end());
        put(list, 0x02014B50, 4), put(list, 20, 2), facts(list), put(list, 0, 2), put(list, 0, 2), put(list, 0, 2), put(list, 0, 4), put(list, at, 4);
        list.insert(list.end(), f.name.begin(), f.name.end());
    }
    const uint32_t at = (uint32_t)out.size();
    out.insert(out.end(), list.begin(), list.end());
    put(out, 0x06054B50, 4), put(out, 0, 4), put(out, (uint32_t)files.size(), 2), put(out, (uint32_t)files.size(), 2);
    put(out, (uint32_t)list.size(), 4), put(out, at, 4), put(out, 0, 2);
    return out;
}

bool VitaUnlock(const Job& job)
{
    const RomConsole& row = *job.rom.console;
    const auto too_large = [&](uint64_t size) {
        return size > kVitaLocked && !job.Fail(std::format("this game has {} MB, and RecompArch can't install an encrypted {} game over {} MB yet", (size + (1u << 20) - 1) >> 20, row.name, kVitaLocked >> 20));
    };
    const std::string broken = "Damaged or incomplete: the game's package.";
    std::vector<ZipFile> files;
    std::error_code ec;
    fs::path picked = fs::absolute(job.file, ec);
    if (EndingOf(job.file) == ".vpk")
    {
        Bytes zip;
        if (too_large(fs::file_size(job.file, ec))) return false;
        if (!Whole(job.file, kVitaLocked, zip)) return job.Fail("the file can't be read");
        if (!ReadZip({ zip.data(), zip.size() }, files)) return job.Fail(broken);
        for (size_t i = files.size(); i-- > 0;)
        {
            ZipFile& f = files[i];
            if (f.size < kVitaLicence.size_min || f.size > kVitaLicence.size_max) continue;
            Bytes b = f.how ? vita::Unpack({ f.data.data(), f.data.size() }, f.size) : f.data;
            const bool licence = IsVitaLicence(b);
            PlayerKey_Wipe(b.data(), b.size());
            if (!licence) continue;
            PlayerKey_Wipe(f.data.data(), f.data.size());
            PlayerKey_Wipe(zip.data(), zip.size());
            files.erase(files.begin() + (ptrdiff_t)i);
        }
    }
    else
    {
        RomSet set;
        RomInfo info;
        if (!VitaReadSet(row, job.file, 0, info, &set, job.error) || too_large(set.Bytes())) return false;
        if (set.files.size() > 65000) return job.Fail("the game's folder has more files than a Vita package can hold");
        picked = picked.parent_path();
        for (const RomSet::File& f : set.files)
        {
            ZipFile z;
            z.name = f.to.substr(std::strlen("folder/"));
            z.flags = 0x800;   // (its name is UTF-8)
            if (!Whole(f.from, kVitaLocked, z.data)) return job.Fail("the file " + Utf8(f.from.filename()) + " can't be read");
            RomCrc32 crc;
            crc.Add(z.data.data(), z.data.size());
            z.crc = ~crc.value, z.size = (uint32_t)z.data.size();
            files.push_back(std::move(z));
        }
    }
    // the game's programs, unpacked
    std::vector<VitaProgramFile> programs;
    std::vector<size_t> which;
    uint64_t unpacked = 0;
    for (size_t i = 0; i < files.size(); i++)
    {
        const ZipFile& f = files[i];
        const vita::Bytes data{ f.data.data(), f.data.size() };
        const Bytes start = f.how ? vita::Unpack(data, 8) : Bytes(f.data.begin(), f.data.begin() + (ptrdiff_t)std::min<size_t>(8, f.data.size()));
        if (!Starts(start, 0, "SCE\0", 4)) continue;
        if (too_large(unpacked += f.size)) return false;
        Bytes all = f.how ? vita::Unpack(data, f.size) : f.data;
        RomCrc32 crc;
        crc.Add(all.data(), all.size());
        if (all.size() != f.size || ~crc.value != f.crc) return job.Fail("Damaged or incomplete: " + f.name + ".");
        programs.push_back({ f.name, std::move(all) });
        which.push_back(i);
    }
    const fs::path& given = job.progress.answers.licence;
    const VitaOpenResult r = VitaPlain_Open(programs, job.rom.title, picked, given.empty() ? nullptr : &given);
    if (r.what == VitaOpen::AskLicence) return job.Ask(InstallNeeds::Licence, r.message);
    if (r.what != VitaOpen::Plain) return job.Fail(r.message);
    for (size_t n = 0; n < which.size(); n++)
    {
        ZipFile& f = files[which[n]];
        RomCrc32 crc;
        crc.Add(programs[n].bytes.data(), programs[n].bytes.size());
        f.how = 0, f.crc = ~crc.value, f.size = (uint32_t)programs[n].bytes.size();
        f.data = std::move(programs[n].bytes);
    }
    const Bytes zip = WriteZip(files);
    if (too_large(zip.size())) return false;
    if (vita::LookAtPackage({ zip.data(), zip.size() }) != vita::PackageKind::Fine) return job.Fail(broken);
    RomSet set;
    set.main = "folder/game.vpk";
    set.files = { { job.file, set.main, zip.size(), true } };
    set.read = [&](const RomSet::File&, const std::function<bool(const uint8_t*, size_t)>& write, std::string&) { return write(zip.data(), zip.size()); };
    return job.Copy(set);
}

// ---- Wii U --------------------------------------------------------------------------------------------------------------

fs::path WiiuPicked(const fs::path& file)
{
    std::error_code ec;
    return NameOf(file) == "title.tmd" ? fs::absolute(file, ec).parent_path() : file;
}
bool WiiuMine(const fs::path& file)
{
    const std::string ending = EndingOf(file);
    if (!PlayerKey_Supported() || (ending != ".wud" && ending != ".wux" && NameOf(file) != "title.tmd")) return false;
    if (ending == ".tmd")
    {
        // (a game or a demo, not an update, an add-on or a part of the system; and it lists as many contents as it has room for)
        const Bytes tmd = StartOf(file, 0x1E0);
        std::error_code ec;
        const size_t contents = tmd.size() == 0x1E0 ? tmd[0x1DE] << 8 | tmd[0x1DF] : 0;
        if (!contents || (!Starts(tmd, 0x18C, "\0\5\0\0", 4) && !Starts(tmd, 0x18C, "\0\5\0\2", 4)) || fs::file_size(file, ec) < 0xB04 + contents * 0x30) return false;
    }
    const WiiuSource s = WiiuPlain_Detect(WiiuPicked(file));
    return s == WiiuSource::Wud || s == WiiuSource::Wux || s == WiiuSource::Nus;
}
bool WiiuRead(const RomConsole& row, const fs::path& file, uint64_t title, RomInfo& out, std::string& error)
{
    if (!ReadFile(row, file, title, out, error)) return false;
    const fs::path picked = WiiuPicked(file);
    if (picked == file) return true;
    Rom_NameOf(picked.filename() += ".x", out);   // (a title's folder has the game's name, title.tmd hasn't)
    if (out.title.empty()) out.title = out.id;
    return true;
}
// The program in code/ that the console starts: the one cos.xml names, else the only one
std::string WiiuProgram(const fs::path& game)
{
    std::vector<std::string> found;
    std::error_code ec;
    for (fs::directory_iterator it(game / "code", ec), end; !ec && it != end; it.increment(ec))
        if (EndingOf(it->path()) == ".rpx") found.push_back(Utf8(it->path().filename()));
    Bytes xml;
    if (Whole(game / "code" / "cos.xml", 1u << 20, xml))
    {
        const std::string text(xml.begin(), xml.end());
        size_t from = text.find("<argstr");
        from = from == std::string::npos ? from : text.find('>', from);
        const size_t to = from == std::string::npos ? from : text.find("</argstr>", from);
        if (to != std::string::npos)
        {
            std::string name = text.substr(from + 1, to - from - 1);
            name.resize(std::min(name.size(), name.find(' ')));
            for (const std::string& f : found)
                if (Lower(f) == Lower(name)) return f;
        }
    }
    return found.size() == 1 ? found[0] : std::string();
}
// Opens what the player picked and writes this game (0: the only one) to `out`; asks for the disc's key if it is needed
WiiuOpenResult WiiuOpenTitle(const Job& job, const fs::path& out, uint64_t title)
{
    const InstallAnswers& given = job.progress.answers;
    WiiuLimits limits;
    limits.total = kInstallMaxBytes;
    limits.done = &job.progress.done;
    limits.expected = &job.progress.total;
    limits.cancel = &job.progress.cancel;
    WiiuOpenResult r;
    if (given.discKey.empty()) r = WiiuPlain_InstallWithKeyFile(WiiuPicked(job.file), out, nullptr, limits, title);
    else
    {
        std::vector<std::array<uint8_t, 16>> keys;
        r.what = WiiuOpen::AskDiscKey;
        r.message = "That file doesn't hold a disc key (16 bytes, or 32 hex digits).";
        WiiuPlain_ReadDiscKeys(given.discKey, keys);
        for (const auto& key : keys)   // (a list of several discs' keys: the one that opens this disc)
        {
            r = WiiuPlain_InstallWithKeyFile(WiiuPicked(job.file), out, key.data(), limits, title);
            if (r.what != WiiuOpen::AskDiscKey) break;
        }
        if (!keys.empty()) WiiuPlain_Wipe(keys.data(), keys.size() * sizeof(keys[0]));
    }
    if (r.what == WiiuOpen::AskDiscKey) job.Ask(InstallNeeds::DiscKey, r.message);
    return r;
}
bool WiiuUnlock(const Job& job)
{
    const fs::path out = job.to / "folder";
    const WiiuOpenResult r = WiiuOpenTitle(job, out, job.progress.answers.title);
    if (r.what == WiiuOpen::AskDiscKey) return false;
    if (r.what == WiiuOpen::AskTitle)
    {
        job.Ask(InstallNeeds::Title, r.message);
        for (const WiiuDiscTitle& t : r.titles) job.progress.question.titles.push_back({ t.id, t.name.empty() ? std::format("{:016X}", t.id) : t.name });
        return false;
    }
    if (r.what != WiiuOpen::Plain) return job.Fail(r.message);
    const std::string program = WiiuProgram(out);
    if (program.empty()) return job.Fail("this Wii U title has no program to start: it is an update or an add-on, not a game");
    return RomSet_ListInstall(job.to, "folder/code/" + program, job.marker, &job.progress.cancel, job.error);
}
bool WiiuFindTitle(const Job& job, const std::string& id, RomInfo& rom)
{
    if (EndingOf(job.file) == ".tmd") return false;   // (one game)
    // (no game has the number 1: asked for that one, the disc's list comes back, and nothing is installed)
    const WiiuOpenResult r = WiiuOpenTitle(job, job.to / "folder", 1);
    if (r.what == WiiuOpen::AskDiscKey) return false;
    if (r.what != WiiuOpen::AskTitle) return job.Fail(r.message);
    for (const WiiuDiscTitle& t : r.titles)
    {
        if (!ReadFile(*job.rom.console, job.file, t.id, rom, job.error)) return false;
        if (rom.id != id) continue;
        job.progress.answers.title = t.id;
        if (!t.name.empty()) rom.title = t.name;
        return true;
    }
    return false;
}

// ---- Nintendo 3DS -------------------------------------------------------------------------------------------------------

bool N3dsMine(const fs::path& file)
{
    const std::string ending = EndingOf(file);
    const bool program = ending == ".cxi" || ending == ".app";
    if (!program && ending != ".cia" && ending != ".3ds" && ending != ".cci") return false;
    const Bytes start = StartOf(file, 0x104);
    if (!Starts(start, 0x100, program ? "NCCH" : "NCSD", 4) && !(ending == ".cia" && Starts(start, 0, "\x20\x20\0\0", 4))) return false;
    n3ds::FileSource source(file);
    const bool locked = source.IsOpen() && N3dsPlain_IsEncrypted(source);
    return locked ? PlayerKey_Supported() : ending == ".cia";   // (a readable program or card image is the row's own)
}
bool N3dsUnlock(const Job& job)
{
    std::error_code ec;
    const uint64_t size = fs::file_size(job.file, ec);
    if (ec || size > kCardMost) return job.Fail(ec ? "the file can't be read" : "this file is larger than any 3DS game");
    if (!Install_RoomFor(job.to, size, job.error)) return false;
    job.progress.total = size;
    const fs::path& given = job.progress.answers.seeds;
    std::vector<fs::path> seeds = { PlayerKey_Path(PlayerKey::N3ds).parent_path() / "seeddb.bin", fs::path(job.file).replace_filename("seeddb.bin") };
    if (!given.empty()) seeds.push_back(given);
    const N3dsOpenResult r = N3dsPlain_Install(job.file, job.to / "folder" / "game.cxi", seeds, &job.progress.done, &job.progress.cancel);
    if (r.what == N3dsOpen::AskSeed)
        return job.Ask(InstallNeeds::Seeds, (given.empty() ? "" : "That file doesn't hold this game's seed. ") + r.message + " Choose the seeddb.bin file that holds it.");
    if (r.what != N3dsOpen::Plain) return job.Fail(r.what == N3dsOpen::AlreadyPlain ? "the file changed while it was being installed" : r.message);
    return RomSet_ListInstall(job.to, "folder/game.cxi", job.marker, &job.progress.cancel, job.error);
}

// ---- PSP: one program ---------------------------------------------------------------------------------------------------

// The program in the file, and whether the file is a game from the PlayStation Store
bool PspProgram(const fs::path& file, Bytes& program, bool& store)
{
    Bytes all;
    store = false;
    if (!Whole(file, kProgramMost, all)) return false;
    if (!Starts(all, 0, "\0PBP", 4)) return program = std::move(all), true;
    const vita::Bytes b{ all.data(), all.size() };
    const uint32_t from = b.At(0x20, 4), to = b.At(0x24, 4);
    if (to < from || to > all.size()) return false;
    store = !PspDrm_PbpContentId(all).empty();
    program.assign(all.begin() + from, all.begin() + to);
    return true;
}
bool PspMine(const fs::path& file)
{
    const std::string name = NameOf(file), ending = EndingOf(file);
    if ((name != "eboot.bin" && ending != ".prx" && ending != ".pbp") || !PlayerKey_Supported()) return false;
    Bytes start = StartOf(file, 0x28);
    if (Starts(start, 0, "~PSP", 4)) return true;
    Bytes program;
    bool store = false;
    return Starts(start, 0, "\0PBP", 4) && PspProgram(file, program, store) && (store || PspPlain_IsEncrypted(program));
}
bool PspUnlock(const Job& job)
{
    Bytes program, boot, plain;
    bool store = false;
    if (!PspProgram(job.file, program, store)) return job.Fail("the file is damaged or cut off");
    if (store) return job.Fail("this is a game from the PlayStation Store for the PSP, which can't be installed yet");
    const bool has_boot = NameOf(job.file) == "eboot.bin" && Whole(fs::path(job.file).replace_filename("BOOT.BIN"), kProgramMost, boot);
    const PspOpenResult r = PspPlain_Open(program, has_boot ? &boot : nullptr, nullptr, false, plain);
    if (r.what != PspOpen::Plain) return job.Fail(r.message);
    RomSet set;
    set.main = "folder/EBOOT.ELF";
    set.files = { { job.file, set.main, plain.size(), true } };
    set.read = [&](const RomSet::File&, const std::function<bool(const uint8_t*, size_t)>& write, std::string&) { return write(plain.data(), plain.size()); };
    return job.Copy(set);
}

// ---- all of them --------------------------------------------------------------------------------------------------------

struct Console
{
    const char* id;
    const char* endings;
    bool (*mine)(const fs::path&);
    bool (*read)(const RomConsole&, const fs::path&, uint64_t, RomInfo&, std::string&);
    bool (*unlock)(const Job&);
};
const Console kConsoles[] = {
    { "ps3", "bin self iso", Ps3Mine, Ps3Read, Ps3Unlock },
    { "vita", "bin", VitaMine, VitaRead, VitaUnlock },
    { "wiiu", "wud wux tmd", WiiuMine, WiiuRead, WiiuUnlock },
    { "n3ds", "cia", N3dsMine, ReadFile, N3dsUnlock },
    { "psp", "bin prx pbp", PspMine, ReadFile, PspUnlock },
};

// Whose the file is, nullptr: nobody's. The hub asks several times in a row about the same file, and some are read whole for it
const Console* Find(const fs::path& file)
{
    static std::mutex s_lock;
    static std::string s_last;
    static const Console* s_what = nullptr;
    const std::string ending = EndingOf(file).empty() ? "" : EndingOf(file).substr(1);
    std::string shown;
    for (const Console& c : kConsoles)
        if (Row(c.id)) shown += c.id;
    std::error_code ec;
    if (shown.empty() || !fs::is_regular_file(file, ec)) return nullptr;
    const uint64_t size = fs::file_size(file, ec);
    const auto time = fs::last_write_time(file, ec).time_since_epoch().count();
    const std::string known = std::format("{}\n{}\n{}\n{}", Utf8(file), size, (long long)time, shown);
    std::lock_guard lock(s_lock);
    if (!ec && known == s_last) return s_what;
    const Console* what = nullptr;
    for (const Console& c : kConsoles)
        if (!what && Row(c.id) && c.mine(file)) what = &c;
    if (!ec) s_last = known, s_what = what;
    return what;
}

// The files come from anywhere, and the callers' threads catch nothing: whatever goes wrong becomes a sentence
template <class Step> bool Guarded(std::string& error, const Step& step)
{
    try
    {
        return step();
    }
    catch (const std::bad_alloc&) { error = "there isn't enough memory to install this game"; }
    catch (const fs::filesystem_error&) { error = "writing the game's files failed"; }
    catch (const std::exception&) { error = "this game can't be installed: its files are damaged"; }
    return false;
}
}   // namespace

bool LockedGame_Is(const fs::path& file)
{
    std::string error;
    return Guarded(error, [&] { return Find(file) != nullptr; });
}

bool LockedGame_NeedsKey(const fs::path& file, PlayerKey& which)
{
    std::string error;
    return Guarded(error, [&] {
        const Console* c = Find(file);
        if (!c) return false;
        const std::string id = c->id, ending = EndingOf(file);
        Bytes all;
        // (each console's "Mine" above takes readable files of these kinds too)
        if (id == "ps3" && ending != ".iso" && Whole(file, kProgramMost, all) && (Ps3Plain_Kind(all) == Ps3FileKind::FakeSelf || Ps3Plain_Kind(all) == Ps3FileKind::PlainElf)) return false;
        if (id == "vita" && ending == ".bin" && Whole(file, kProgramMost, all) && !VitaPlain_IsEncrypted(all)) return false;
        if (id == "n3ds")
        {
            n3ds::FileSource source(file);
            if (!source.IsOpen() || !N3dsPlain_IsEncrypted(source)) return false;
        }
        which = id == "ps3" ? PlayerKey::Ps3 : id == "vita" ? PlayerKey::Vita : id == "wiiu" ? PlayerKey::WiiU : id == "n3ds" ? PlayerKey::N3ds : PlayerKey::Psp;
        return true;
    });
}

std::vector<std::string> LockedGame_Endings()
{
    std::vector<std::string> out;
    for (const Console& c : kConsoles)
    {
        if (!Row(c.id)) continue;
        std::istringstream list(c.endings);
        for (std::string e; list >> e;)
            if (std::find(out.begin(), out.end(), e) == out.end()) out.push_back(e);
    }
    return out;
}

bool LockedGame_Read(const fs::path& file, uint64_t title, RomInfo& out, std::string& error)
{
    return Guarded(error, [&] {
        const Console* c = Find(file);
        const RomConsole* row = c ? Row(c->id) : nullptr;
        if (!row) return error = "the file can't be read", false;
        return c->read(*row, file, title, out, error);
    });
}

bool LockedGame_FindTitle(const fs::path& file, const std::string& id, const fs::path& scratch, RomInfo& rom, InstallProgress& progress, std::string& error)
{
    progress.question = {};
    error.clear();
    return Guarded(error, [&] {
        const Console* c = Find(file);
        RomInfo first;
        std::string marker;
        if (!c || std::strcmp(c->id, "wiiu") || !LockedGame_Read(file, 0, first, error)) return false;
        return WiiuFindTitle({ file, first, scratch, marker, progress, error }, id, rom);
    });
}

bool LockedGame_Unlock(const fs::path& file, const RomInfo& rom, const fs::path& to, std::string& marker, InstallProgress& progress, std::string& error)
{
    progress.question = {};
    if (Guarded(error, [&] {
            const Console* c = Find(file);
            if (!c) return error = "the file can't be read", false;
            return c->unlock({ file, rom, to, marker, progress, error });
        })) return true;
    if (progress.cancel) error = "canceled", progress.question = {};
    return false;
}
#endif
