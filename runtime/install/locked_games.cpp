// SPDX-License-Identifier: GPL-3.0-or-later
// Encrypted games at install (locked_games.h): which file is whose, its ID, and the readable copy.
#include "locked_games.h"

#ifdef __ANDROID__   // (the app plays none of these consoles yet)
bool LockedGame_Is(const std::filesystem::path&) { return false; }
std::vector<std::string> LockedGame_Endings() { return {}; }
bool LockedGame_Read(const std::filesystem::path&, uint64_t, RomInfo&, std::string& error) { return error = "this app can't install such games yet", false; }
bool LockedGame_FindTitle(const std::filesystem::path&, const std::string&, const std::filesystem::path&, RomInfo&, InstallProgress&, std::string&) { return false; }
bool LockedGame_Unlock(const std::filesystem::path&, const RomInfo&, const std::filesystem::path&, std::string&, InstallProgress&, std::string& error)
{
    return error = "this app can't install such games yet", false;
}
#else

#include "../disc/disc_files.h"
#include "../disc/disc_image.h"
#include "../platform/utf8_text.h"
#include "../vita/vita_package.h"
#include "file_names.h"
#include "game_licence.h"
#include "n3ds_plain.h"
#include "player_key.h"
#include "player_key_named.h"
#include "ps3_package.h"
#include "ps3_plain.h"
#include "psp_npdrm.h"
#include "psp_plain.h"
#include "rom_disc.h"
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
        text.assign(stored.begin(), stored.end());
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
    if (ending == ".pkg")
    {
        const Bytes start = StartOf(file, 0x80);
        return Ps3Package::Is(start) && (PlayerKey_Supported() || !Ps3Package::NeedsKey(start));
    }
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
    if (EndingOf(file) == ".iso" || EndingOf(file) == ".pkg") return ReadFile(row, file, title, out, error);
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

// A package: what lies in it is a game's folder on the console's disk (PARAM.SFO, USRDIR/...). Its main program is opened before anything
// is written, so a game whose licence isn't there leaves nothing readable behind, not even its data
bool Ps3UnlockPackage(const Job& job)
{
    Ps3Programs programs(job, job.file);
    if (Ps3Package::NeedsKey(StartOf(job.file, 0x80)) && !programs.keys.Load(PlayerKey::Ps3)) return job.Fail(PlayerKey_NeededError(PlayerKey::Ps3, "This PS3 game"));
    Ps3Package package;
    switch (package.Open(job.file, programs.keys.values))
    {
    case Ps3PackageOpen::Ok: break;
    case Ps3PackageOpen::MissingValue: return job.Fail(Ps3Plain_DecryptMessage(Ps3Decrypt::MissingValues, { kPs3PackageKey }));
    case Ps3PackageOpen::WrongValue: return job.Fail("The value " + std::string(kPs3PackageKey) + " in your key file doesn't open this package: it is wrong, or the package is damaged.");
    case Ps3PackageOpen::NotSupported: return job.Fail(Ps3Plain_DecryptMessage(Ps3Decrypt::NotSupported, {}));
    case Ps3PackageOpen::Damaged: return job.Fail("this package is damaged or cut off");
    }
    RomSet set;
    std::map<std::string, const Ps3PackageFile*> entries;
    const Ps3PackageFile *main = nullptr, *about = nullptr;
    std::string locked;   // data files that stay as they are
    for (const Ps3PackageFile& f : package.Files())
    {
        if (IsPs3Licence(f.path, f.size)) continue;
        const std::string to = "folder/" + f.path, low = Lower(f.path);
        set.files.push_back({ job.file, to, f.size, true });
        entries[to] = &f;
        if (low == "usrdir/eboot.bin") set.main = to, main = &f;
        if (low == "param.sfo") about = &f;
        if ((low.ends_with(".edat") || low.ends_with(".sdat")) && locked.size() < 200) locked += (locked.empty() ? "" : ", ") + f.path;
    }
    const auto whole = [&](const Ps3PackageFile& f, Bytes& b) {
        b.clear();
        b.reserve((size_t)f.size);
        return package.Read(f, [&](const uint8_t* p, size_t n) { return b.insert(b.end(), p, p + n), true; });
    };
    Bytes sfo;
    const bool update = about && about->size <= (1u << 20) && whole(*about, sfo) && vita::SfoText({ sfo.data(), sfo.size() }, "CATEGORY") == "GD";
    if (!main || update) return job.Fail("this package is an update or an add-on, not a whole game: it can't be installed yet");
    Bytes file, plain;
    if (main->size > kProgramMost || !whole(*main, file)) return job.Fail("this package is damaged or cut off");
    if (!programs.Open(file, main->path, true, plain)) return false;
    set.read = [&](const RomSet::File& f, const RomSet::Write& write, std::string& error) {
        const Ps3PackageFile& e = *entries[f.to];
        if (&e == main) return write(plain.data(), plain.size());
        bool program = false, first = true, stopped = false;
        Bytes b, p;
        const bool read = package.Read(e, [&](const uint8_t* data, size_t n) {
            // (what kind of file it is, its first bytes say; a program is opened whole)
            if (first) program = e.size >= 64 && e.size <= kProgramMost && !std::memcmp(data, "SCE\0\0\0\0\2", 8);
            first = false;
            if (program) return b.insert(b.end(), data, data + n), true;
            return write(data, n) || (stopped = true, false);
        });
        if (!read) return stopped ? false : (error = "this package is damaged: " + e.path + " can't be read", false);
        return !program || (programs.Open(b, e.path, false, p) && write(p.data(), p.size()));
    };
    if (!job.Copy(set, kBluRayMost)) return false;
    if (!locked.empty()) job.progress.note = "These data files stay encrypted: " + locked + ". The game may stop where it needs them.";
    return true;
}

bool Ps3Unlock(const Job& job)
{
    if (EndingOf(job.file) == ".iso") return Ps3UnlockDisc(job);
    if (EndingOf(job.file) == ".pkg") return Ps3UnlockPackage(job);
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
// The package may have up to 4 GB and is never in memory: its list of files is read from its end, a program is unpacked and opened in
// memory, and everything else goes from the player's file to the new one in pieces, packed as it is.

constexpr uint64_t kVitaPrograms = 512ull << 20;   // all of a game's programs together, and any one file: more the build step takes from nobody
constexpr uint64_t kZipMost = 0xFFFFFFFEull;       // what the plain form of a zip can say

struct ZipFile
{
    std::string name;
    uint32_t flags = 0, how = 0, crc = 0;   // how: 0 as it is, 8 packed
    uint64_t packed = 0, size = 0;
    fs::path from;                          // where its bytes lie, as they go into the zip ...
    uint64_t at = 0;
    Bytes data;                             // ... or, for a program that was opened, the bytes themselves
    bool made = false;
};
// Reads `size` bytes of f from `at` on
bool ReadAt(std::ifstream& f, uint64_t at, size_t size, Bytes& out)
{
    out.resize(size);
    f.clear();
    return size == 0 || (f.seekg((std::streamoff)at) && f.read((char*)out.data(), (std::streamsize)size));
}
// The files in a zip. false: it isn't one, is damaged, or needs more than the plain form (over 4 GB, or 65535 files)
bool ReadZip(const fs::path& file, std::vector<ZipFile>& out)
{
    std::error_code ec;
    const uint64_t whole = fs::file_size(file, ec);
    std::ifstream in(file, std::ios::binary);
    Bytes b;
    if (ec || !in || whole < 22 || whole > kZipMost) return false;
    const uint64_t tail = std::min<uint64_t>(whole, 22 + 65535);   // (a comment may stand behind the list's own entry)
    if (!ReadAt(in, whole - tail, (size_t)tail, b)) return false;
    size_t end = (size_t)tail - 22;
    const auto at = [&b](size_t from, int bytes) { return vita::Bytes{ b.data(), b.size() }.At(from, bytes); };
    while (at(end, 4) != 0x06054B50)
        if (end-- == 0) return false;
    const uint32_t count = at(end + 10, 2), listed = at(end + 12, 4), list = at(end + 16, 4);
    if (list > whole || listed > whole - list || !ReadAt(in, list, listed, b)) return false;
    size_t row = 0;
    for (uint32_t n = 0; n < count; n++)
    {
        if (row + 46 > b.size() || at(row, 4) != 0x02014B50) return false;
        ZipFile f;
        f.flags = at(row + 8, 2), f.how = at(row + 10, 2), f.crc = at(row + 16, 4), f.packed = at(row + 20, 4), f.size = at(row + 24, 4);
        const size_t length = at(row + 28, 2);
        const uint64_t local = at(row + 42, 4);
        if (length > b.size() - row - 46) return false;
        f.name.assign((const char*)b.data() + row + 46, length);
        Bytes head;
        if ((f.flags & 1) || (f.how != 0 && f.how != 8) || local + 30 > whole || !ReadAt(in, local, 30, head)) return false;
        const vita::Bytes h{ head.data(), head.size() };
        f.at = local + 30 + h.At(26, 2) + h.At(28, 2);
        if (h.At(0, 4) != 0x04034B50 || f.at > whole || f.packed > whole - f.at || (!f.how && f.packed != f.size)) return false;
        f.from = file;
        row += 46 + length + at(row + 30, 2) + at(row + 32, 2);
        out.push_back(std::move(f));
    }
    return true;
}
// The first `most` bytes of a file in it, unpacked (empty: it can't be read)
Bytes FromZip(const ZipFile& f, uint64_t most)
{
    std::ifstream in;
    OpenUnbuffered(in, f.from);   // (it may be a licence)
    Bytes b;
    // (of a packed one enough to unpack that much: packing makes nothing longer than its own size and a little)
    const uint64_t need = std::min<uint64_t>(f.packed, most + most / 100 + 65536);
    if (!in || !ReadAt(in, f.at, (size_t)need, b)) return {};
    if (f.how)
    {
        Bytes out = vita::Unpack({ b.data(), b.size() }, (size_t)std::min(most, f.size));
        if (f.size <= kVitaLicence.size_max) PlayerKey_Wipe(b.data(), b.size());
        return out;
    }
    b.resize((size_t)std::min<uint64_t>(b.size(), most));
    return b;
}
// Where a zip begins that has these files, and the list at its end: everything of it but their bytes
void ZipHead(const ZipFile& f, Bytes& out)
{
    const auto put = [&out](uint32_t v, int bytes) { for (int i = 0; i < bytes; i++) out.push_back((uint8_t)(v >> 8 * i)); };
    put(20, 2), put(f.flags & 0x800, 2), put(f.how, 2), put(0, 2), put(0x21, 2);   // (no time; 1 January 1980)
    put(f.crc, 4), put((uint32_t)f.packed, 4), put((uint32_t)f.size, 4), put((uint32_t)f.name.size(), 2), put(0, 2);
}
uint64_t ZipSize(const std::vector<ZipFile>& files)
{
    uint64_t n = 22;
    for (const ZipFile& f : files) n += 30 + 46 + 2 * f.name.size() + f.packed;
    return n;
}
bool WriteZip(const std::vector<ZipFile>& files, const RomSet::Write& write, std::string& error)
{
    Bytes list, head;
    uint64_t at = 0;
    const auto put = [](Bytes& b, uint32_t v, int bytes) { for (int i = 0; i < bytes; i++) b.push_back((uint8_t)(v >> 8 * i)); };
    for (const ZipFile& f : files)
    {
        head.clear();
        put(head, 0x04034B50, 4), ZipHead(f, head);
        head.insert(head.end(), f.name.begin(), f.name.end());
        put(list, 0x02014B50, 4), put(list, 20, 2), ZipHead(f, list), put(list, 0, 2), put(list, 0, 2), put(list, 0, 2), put(list, 0, 4), put(list, (uint32_t)at, 4);
        list.insert(list.end(), f.name.begin(), f.name.end());
        at += head.size() + f.packed;
        if (!write(head.data(), head.size())) return false;
        if (f.made)
        {
            if (!write(f.data.data(), f.data.size())) return false;
            continue;
        }
        std::ifstream in(f.from, std::ios::binary);
        bool stopped = false;
        if (!in || !in.seekg((std::streamoff)f.at) || !RomReadPieces(in, f.packed, [&](const uint8_t* p, size_t n) { return write(p, n) || (stopped = true, false); }))
            return stopped ? false : (error = "the file " + Utf8(f.from.filename()) + " can't be read", false);
    }
    const uint32_t size = (uint32_t)list.size();
    put(list, 0x06054B50, 4), put(list, 0, 4), put(list, (uint32_t)files.size(), 2), put(list, (uint32_t)files.size(), 2);
    put(list, size, 4), put(list, (uint32_t)at, 4), put(list, 0, 2);
    return write(list.data(), list.size());
}

bool VitaMine(const fs::path& file)
{
    const RomConsole* row = Row("vita");
    std::error_code ec;
    if (EndingOf(file) == ".vpk")
    {
        std::vector<ZipFile> files;
        if (!PlayerKey_Supported() || !Starts(StartOf(file, 4), 0, "PK\3\4", 4) || fs::file_size(file, ec) > row->largest || !ReadZip(file, files)) return false;
        for (const ZipFile& f : files)
            if (Lower(f.name) == "eboot.bin") return VitaPlain_IsEncrypted(FromZip(f, 0x10000));
        return false;
    }
    Bytes b;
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

bool VitaUnlock(const Job& job)
{
    const RomConsole& row = *job.rom.console;
    const uint64_t most = std::min(row.largest, kZipMost);
    const auto megabytes = [](uint64_t n) { return (n + (1u << 20) - 1) >> 20; };
    const auto too_large = [&](uint64_t size) {
        return size > most && !job.Fail(std::format("this game has {} MB, and RecompArch can't install a {} game over {} MB yet", megabytes(size), row.name, most >> 20));
    };
    std::vector<ZipFile> files;
    std::error_code ec;
    fs::path picked = fs::absolute(job.file, ec);
    if (EndingOf(job.file) == ".vpk")
    {
        if (too_large(fs::file_size(job.file, ec))) return false;
        // (several entries may name the same bytes: together they can't be more than the zip itself has)
        uint64_t all = 0;
        const bool read = ReadZip(job.file, files);
        for (const ZipFile& f : files) all += f.packed;
        if (!read || all > fs::file_size(job.file, ec)) return job.Fail("Damaged or incomplete: the game's package.");
        for (size_t i = files.size(); i-- > 0;)
        {
            if (files[i].size < kVitaLicence.size_min || files[i].size > kVitaLicence.size_max) continue;
            Bytes b = FromZip(files[i], files[i].size);
            const bool licence = IsVitaLicence(b);
            PlayerKey_Wipe(b.data(), b.size());
            if (licence) files.erase(files.begin() + (ptrdiff_t)i);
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
            z.from = f.from, z.packed = z.size = f.size;
            files.push_back(std::move(z));
        }
    }
    for (const ZipFile& f : files)
        if (f.size > kVitaPrograms) return job.Fail(std::format("a file of this game has {} MB ({}), and {} MB is the most that can be built yet", megabytes(f.size), f.name, kVitaPrograms >> 20));
    // the game's programs, unpacked
    std::vector<VitaProgramFile> programs;
    std::vector<size_t> which;
    uint64_t unpacked = 0;
    for (size_t i = 0; i < files.size(); i++)
    {
        const ZipFile& f = files[i];
        if (job.progress.cancel) return false;
        if (!Starts(FromZip(f, 8), 0, "SCE\0", 4)) continue;
        if ((unpacked += f.size) > kVitaPrograms) return job.Fail("this game's programs are larger than any Vita game's");
        Bytes all = FromZip(f, f.size);
        RomCrc32 crc;
        crc.Add(all.data(), all.size());
        if (all.size() != f.size || (EndingOf(job.file) == ".vpk" && ~crc.value != f.crc)) return job.Fail("Damaged or incomplete: " + f.name + ".");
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
        f.how = 0, f.crc = ~crc.value, f.packed = f.size = programs[n].bytes.size();
        f.data = std::move(programs[n].bytes);
        f.made = true;
    }
    if (too_large(ZipSize(files)) || !Install_RoomFor(job.to, ZipSize(files), job.error)) return false;
    // (a zip says each file's checksum before its bytes: a folder's files are read once for that)
    if (EndingOf(job.file) != ".vpk")
        for (ZipFile& f : files)
        {
            if (f.made) continue;
            std::ifstream in(f.from, std::ios::binary);
            RomCrc32 crc;
            if (!in || !RomReadPieces(in, f.size, [&](const uint8_t* p, size_t n) { return crc.Add(p, n), !job.progress.cancel; })) return job.Fail("the file " + Utf8(f.from.filename()) + " can't be read");
            f.crc = ~crc.value;
        }
    RomSet set;
    set.main = "folder/game.vpk";
    set.files = { { job.file, set.main, ZipSize(files), true } };
    set.read = [&](const RomSet::File&, const RomSet::Write& write, std::string& error) { return WriteZip(files, write, error); };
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
        size_t from = text.find("<argv0");
        from = from == std::string::npos ? from : text.find('>', from);
        const size_t to = from == std::string::npos ? from : text.find("</argv0>", from);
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
// A disc whose program is encrypted. (One with a readable program is the row's own: RomConsole::disc)
struct PspDiscParts
{
    std::unique_ptr<DiscSource> in;
    RomDisc what;    // its program as it is on the disc
    Bytes boot;      // a BOOT.BIN that is a readable program: the same program a second time, which some discs have
};
bool PspIsImage(const fs::path& file)
{
    const std::string ending = EndingOf(file);
    return ending == ".iso" || ending == ".cso" || ending == ".chd";
}
bool PspOpenDisc(const fs::path& file, PspDiscParts& out)
{
    // (an .iso is many consoles' ending: the system's name in its volume descriptor first, before anything is opened)
    if (EndingOf(file) == ".iso")
    {
        uint8_t name[16] = {};
        std::ifstream f(file, std::ios::binary);
        if (!f.seekg(16 * 2048) || !f.read((char*)name, sizeof(name)) || std::memcmp(name, "\1CD001\1\0PSP GAME", 16)) return false;
    }
    std::string why;
    DiscVolume volume;
    DiscFile f;
    out.in = DiscImage_Open(file, &why);
    if (!out.in || !DiscFiles_Volume(*out.in, volume) || volume.system != "PSP GAME") return false;
    if (!DiscFiles_Find(*out.in, "PSP_GAME/SYSDIR/EBOOT.BIN", f) || !DiscFiles_Read(*out.in, f, out.what.program) || !PspPlain_IsEncrypted(out.what.program)) return false;
    if (DiscFiles_Find(*out.in, "PSP_GAME/SYSDIR/BOOT.BIN", f) && DiscFiles_Read(*out.in, f, out.boot) && !PspPlain_UsableBootBin(out.boot)) out.boot.clear();
    Bytes sfo;
    if (DiscFiles_Find(*out.in, "PSP_GAME/PARAM.SFO", f) && DiscFiles_Read(*out.in, f, sfo, 1u << 20)) out.what.title = OneLine(vita::SfoText({ sfo.data(), sfo.size() }, "TITLE"));
    return true;
}
bool PspRead(const RomConsole& row, const fs::path& file, uint64_t title, RomInfo& out, std::string& error)
{
    if (!PspIsImage(file)) return ReadFile(row, file, title, out, error);
    PspDiscParts disc;
    if (!PspOpenDisc(file, disc)) return error = "this PSP disc can't be read: its image is damaged or cut off", false;
    return RomSet_ReadOpenedDisc(row, *disc.in, file, disc.what, out, nullptr, error);
}
// The game's other programs on the disc that are encrypted too: they stay so. (Not the system's update, which isn't the game's)
std::string PspLockedModules(DiscSource& disc, const std::atomic<bool>& cancel)
{
    std::string names;
    DiscFile start;
    if (!DiscFiles_Find(disc, "PSP_GAME/USRDIR", start)) return names;
    std::vector<std::pair<DiscFile, std::string>> todo{ { start, "" } };
    std::set<uint64_t> been;
    for (size_t files = 0; !todo.empty() && files < 20000 && !cancel;)
    {
        const std::pair<DiscFile, std::string> at = todo.back();
        todo.pop_back();
        std::vector<DiscFile> list;
        if (!been.insert(at.first.sector).second || !DiscFiles_List(disc, at.first, list)) continue;
        for (const DiscFile& f : list)
        {
            files++;
            if (f.folder) todo.push_back({ f, at.second + f.name + "/" });
            uint8_t first[2048];
            if (f.folder || !Lower(f.name).ends_with(".prx") || f.size < 4 || !disc.read_data(f.sector, 1, first) || std::memcmp(first, "~PSP", 4)) continue;
            if (names.size() > 200) return names + ", ...";
            names += (names.empty() ? "" : ", ") + at.second + f.name;
        }
    }
    return names;
}
bool PspUnlockDisc(const Job& job)
{
    PspDiscParts disc;
    if (!PspOpenDisc(job.file, disc)) return job.Fail("this PSP disc can't be read: its image is damaged or cut off");
    RomInfo info;
    RomSet set;
    if (!RomSet_ReadOpenedDisc(*job.rom.console, *disc.in, job.file, disc.what, info, &set, job.error)) return false;
    set.program.clear();
    const PspOpenResult r = PspPlain_Open(disc.what.program, disc.boot.empty() ? nullptr : &disc.boot, nullptr, false, set.program);
    if (r.what != PspOpen::Plain) return job.Fail(r.message);
    if (!job.Copy(set)) return false;
    if (const std::string left = PspLockedModules(*disc.in, job.progress.cancel); !left.empty())
        job.progress.note = "These parts of the game stay encrypted: " + left + ". The game may stop where it needs them.";
    return true;
}

bool PspMine(const fs::path& file)
{
    const std::string name = NameOf(file), ending = EndingOf(file);
    if (PspDiscParts disc; PspIsImage(file)) return PspOpenDisc(file, disc) && (PlayerKey_Supported() || !disc.boot.empty());
    if ((name != "eboot.bin" && ending != ".prx" && ending != ".pbp") || !PlayerKey_Supported()) return false;
    Bytes start = StartOf(file, 0x28);
    if (Starts(start, 0, "~PSP", 4)) return true;
    Bytes program;
    bool store = false;
    return Starts(start, 0, "\0PBP", 4) && PspProgram(file, program, store) && (store || PspPlain_IsEncrypted(program));
}
bool PspUnlock(const Job& job)
{
    if (PspIsImage(job.file)) return PspUnlockDisc(job);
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
    { "ps3", "bin self iso pkg", Ps3Mine, Ps3Read, Ps3Unlock },
    { "vita", "bin", VitaMine, VitaRead, VitaUnlock },
    { "wiiu", "wud wux tmd", WiiuMine, WiiuRead, WiiuUnlock },
    { "n3ds", "cia", N3dsMine, ReadFile, N3dsUnlock },
    { "psp", "bin prx pbp iso cso chd", PspMine, PspRead, PspUnlock },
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
