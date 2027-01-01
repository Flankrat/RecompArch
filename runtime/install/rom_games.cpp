// SPDX-License-Identifier: GPL-3.0-or-later
// Games that are one file (rom_games.h): the consoles, and reading and checking their files.
#include "rom_games.h"
#include "game_file.h"
#include "library_consoles.h"
#include "releases.h"
#include "rom_disc.h"
#include "rom_parts.h"
#include "rom_sets.h"
#include "unsupported_consoles.h"
#include "../game.h"
#include "retro_vb/vb_cartridge.h"
#include "../nds/nds_file.h"
#include "../ps1/ps1_boot.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include "snes/snes_cartridge.h"

namespace fs = std::filesystem;

namespace
{
// ---- Game Boy: the header's own checksum (0x14D, over 0x134-0x14C) tells a game from other files;
// the real console starts nothing without it. 0x143: 0x80 or 0xC0 when it was made for the Color.
bool GameBoyHeader(const uint8_t* rom, size_t size, std::string& title)
{
    if (size < 0x8000) return false;
    uint8_t sum = 0;
    for (int i = 0x134; i <= 0x14C; i++) sum = (uint8_t)(sum - rom[i] - 1);
    if (sum != rom[0x14D]) return false;
    title.clear();
    for (int i = 0x134; i < 0x143 && rom[i] >= 0x20 && rom[i] < 0x7F; i++) title += (char)rom[i];
    while (!title.empty() && title.back() == ' ') title.pop_back();
    return true;
}
bool IsGameBoy(const uint8_t* rom, size_t size, std::string& title)
{
    return GameBoyHeader(rom, size, title) && !(rom[0x143] & 0x80);
}
bool IsGameBoyColor(const uint8_t* rom, size_t size, std::string& title)
{
    return GameBoyHeader(rom, size, title) && (rom[0x143] & 0x80);
}

// ---- Game Boy Advance: a fixed byte at 0xB2 and the header's checksum at 0xBD (over 0xA0-0xBC), without which the real console
// starts nothing. The console maker's picture (0x04-0x9F) isn't looked at: free programs may leave it empty.
bool IsAdvance(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    if (size < 0xC0 || size > (32u << 20) || rom[0xB2] != 0x96) return false;
    uint8_t sum = 0;
    for (int i = 0xA0; i < 0xBD; i++) sum = (uint8_t)(sum - rom[i]);
    if ((uint8_t)(sum - 0x19) != rom[0xBD]) return false;
    for (int i = 0xA0; i < 0xAC && rom[i] >= 0x20 && rom[i] < 0x7F; i++) title += (char)rom[i];
    while (!title.empty() && title.back() == ' ') title.pop_back();
    return true;
}

// ---- NES: the file's mark, and a file as long as its header says it is (runtime/nes/nes_file.c reads the rest when the game
// is opened and says what doesn't fit). No name in it.
bool IsNes(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    if (size < 16 || std::memcmp(rom, "NES\x1A", 4) != 0) return false;
    const bool two = (rom[7] & 0x0C) == 8;   // (NES 2.0: bigger sizes; an E in front of one is a power of two, read elsewhere)
    const size_t trainer = rom[6] & 4 ? 512 : 0, high = two ? rom[9] & 15 : 0;
    return high == 15 || size >= 16 + trainer + (high << 8 | rom[4]) * 0x4000;
}

// ---- SNES: there is no mark; runtime/snes/snes_cartridge.c judges how much a file looks like one. A cartridge with an extra
// chip that the console here doesn't have yet isn't taken: it could never be played.
#ifndef __ANDROID__
bool IsSnes(const uint8_t* rom, size_t size, std::string& title)
{
    SnesCartridge cart;
    title.clear();
    if (!snes_cartridge_read(rom, size, &cart)) return false;
    title = cart.title;
    return true;
}
const char* SnesRefuse(const uint8_t* rom, size_t size)
{
    SnesCartridge cart;
    if (!snes_cartridge_read(rom, size, &cart) || snes_cartridge_known(&cart)) return nullptr;
    // (as retro_mesen/snes_machine.cpp says it)
    return snes_chip_known(cart.chip)
               ? "RecompArch knows the extra chip in this SNES game's cartridge, but not a cartridge like this one: the game's size or "
                 "the chip's memory is unusual."
               : "This SNES game's cartridge has an extra chip that RecompArch doesn't know yet.";
}
#endif

// ---- Genesis / Mega Drive: the console's name at 0x100 (a few files have a space before it), which
// later consoles look for before they start a game. The 32X and the Pico write their own there; the
// interleaved .smd copies don't have it in this place.
//
// Two kinds of file carry that name and are no cartridge game. A Mega-CD (Sega CD) disc's image begins with
// "SEGA", where a cartridge has the address of its stack. The consoles' own start-up programs say so in their
// name ("BOOT ROM", "GENESIS OS") and have the type "BR" or "OS" at 0x180, where a game has "GM" or "AI": they are
// Sega's system files, which nobody needs here. (From descriptions of these headers; no such file was looked at.)
constexpr const char* kSaturnDisc = "a Saturn disc, which can't be played yet";
constexpr const char* kDreamcastDisc = "a Dreamcast disc, which can't be played yet";
const char* GenesisOther(const uint8_t* rom, size_t size)
{
    if (size < kRomStart) return nullptr;
    const std::string start((const char*)rom, kRomStart);
    // (discs of three consoles begin with the maker's name, as they are or behind the 16 bytes that a drive reads before a sector)
    for (const size_t at : { (size_t)0, (size_t)16 })
    {
        if (start.compare(at, 15, "SEGA SEGASATURN") == 0) return kSaturnDisc;
        if (start.compare(at, 15, "SEGA SEGAKATANA") == 0) return kDreamcastDisc;
        for (const char* own : { "SEGADISC", "SEGABOOTDISC", "SEGADATADISC" })   // ("SEGADISCSYSTEM" too)
            if (start.compare(at, std::strlen(own), own) == 0) return "a Mega-CD (Sega CD) disc, which can't be played yet";
    }
    // (the whole name, not a part of it: "XX-CD BOOT ROM" ends with it, "GENESIS OS" is all of it; a game called
    // "BOOT ROM RACER" is still a game)
    const std::string type = start.substr(0x180, 3);
    bool named = false;
    for (const size_t at : { (size_t)0x120, (size_t)0x150 })
    {
        std::string title = start.substr(at, 48);
        title.erase(title.find_last_not_of(' ') + 1);   // (npos + 1 = 0: all spaces leaves nothing)
        title.erase(0, title.find_first_not_of(' ') == std::string::npos ? title.size() : title.find_first_not_of(' '));
        const bool boot = title.size() >= 8 && title.compare(title.size() - 8, 8, "BOOT ROM") == 0;
        named = named || boot || title == "GENESIS OS";
    }
    if (named || type == "BR " || type == "OS ")
        return "a console's own start-up program, not a game; no game here needs it";
    return nullptr;
}
// What the player is told. Not that a disc can't be played yet, once its console is there and plays discs: that one says itself why
// it doesn't take this one
const char* GenesisInstead(const uint8_t* rom, size_t size)
{
    const char* what = GenesisOther(rom, size);
    const char* console = what == kSaturnDisc ? "saturn" : what == kDreamcastDisc ? "dc" : nullptr;
    for (size_t i = 0; const RomConsole* c = console ? RomConsole_At(i) : nullptr; i++)
        if (!std::strcmp(c->console, console) && c->disc) return nullptr;
    return what;
}
bool GenesisStart(const uint8_t* rom, size_t size)
{
    if (size < kRomStart || GenesisOther(rom, size)) return false;
    const std::string name((const char*)rom + 0x100, 16);
    if (name.compare(0, 4, "SEGA") != 0 && name.compare(0, 5, " SEGA") != 0) return false;
    return name.find("32X") == std::string::npos && name.find("PICO") == std::string::npos;
}
bool IsGenesis(const uint8_t* rom, size_t size, std::string& title)
{
    if (!GenesisStart(rom, size)) return false;
    title.clear();
    // the name outside Japan, else the one there; padded with spaces, also between words
    for (const size_t at : { (size_t)0x150, (size_t)0x120 })
    {
        for (size_t i = at; i < at + 48; i++)
        {
            const char c = rom[i] >= 0x20 && rom[i] < 0x7F ? (char)rom[i] : ' ';
            if (c != ' ' || (!title.empty() && title.back() != ' ')) title += c;
        }
        while (!title.empty() && title.back() == ' ') title.pop_back();
        if (!title.empty()) break;
    }
    return true;
}

// ---- Virtual Boy: no mark either; runtime/retro_vb/vb_cartridge.h says what tells a cartridge from other files. Visual Basic's
// programs have the same ending: a file that begins like a text isn't even offered, nor one in UTF-16 (its mark, then a plain letter)
// or an empty one.
bool VirtualBoyStart(const uint8_t* rom, size_t size)
{
    const bool wide = size >= 4 && ((rom[0] == 0xFF && rom[1] == 0xFE && !rom[3]) || (rom[0] == 0xFE && rom[1] == 0xFF && !rom[2]));
    return size && !wide && !vb::IsText(rom, size);
}
bool IsVirtualBoy(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    if (!vb::IsCartridge(rom, size)) return false;
    title = vb::CartridgeTitle(rom, size);
    return true;
}

// ---- PlayStation programs by themselves ("PS-X EXE": homebrew, not yet a game's disc). The header is 2 KB; at 0x1C stands how
// many bytes follow it. It holds no title.
bool IsPlayStation(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    if (size <= 0x800 || std::memcmp(rom, "PS-X EXE", 8) != 0) return false;
    const uint32_t bytes = (uint32_t)rom[0x1C] | (uint32_t)rom[0x1D] << 8 | (uint32_t)rom[0x1E] << 16 | (uint32_t)rom[0x1F] << 24;
    return bytes != 0 && bytes <= size - 0x800;
}

// ---- Nintendo DS: the header (the first 0x200 bytes) ends with a CRC-16 of itself (0x15E, over 0x000-0x15D; the
// reflected polynomial 0xA001 from 0xFFFF), which the console checks before it starts a game, and devkitPro's ndstool
// writes for homebrew too. Behind it: where both processors' programs are in the file (0x20/0x2C for the ARM9,
// 0x30/0x3C for the ARM7); a file cut short before their end can't be played. The title is 12 letters at 0.
uint32_t Le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
bool IsNds(const uint8_t* rom, size_t size, std::string& title)
{
    if (size < kRomStart) return false;
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < 0x15E; i++)
    {
        crc ^= rom[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
    }
    if (crc != (uint16_t)(rom[0x15E] | rom[0x15F] << 8)) return false;
    // (both programs inside the file; 64-bit sums, so that no offset near 4 GB wraps around)
    for (const size_t at : { (size_t)0x20, (size_t)0x30 })
        if (Le32(rom + at + 0xC) == 0 || (uint64_t)Le32(rom + at) + Le32(rom + at + 0xC) > size) return false;
    title.clear();
    for (int i = 0; i < 12 && rom[i] >= 0x20 && rom[i] < 0x7F; i++) title += (char)rom[i];
    while (!title.empty() && title.back() == ' ') title.pop_back();
    return true;
}

const char* NdsRefuse(const uint8_t* rom, size_t size) { return nds_file::WhyNot(rom, size); }

#ifndef __ANDROID__
// RomConsole::buttons, each as the console's family reads the controller (Buttons() in its *_family.cpp)
#define TWO_BUTTONS "the D-pad or left stick moves, A or B is A, X or Y is B"
constexpr const char* kGameBoyButtons = TWO_BUTTONS ". Start is Start, and Back is Select.";
constexpr const char* kAdvanceButtons = TWO_BUTTONS ". The shoulder buttons or triggers are L and R, Start is Start, and Back is Select.";
constexpr const char* kVirtualBoyButtons = "the D-pad or left stick is the left D-pad, the right stick is the right one, A or B is A, X or Y is B. "
                                           "The shoulder buttons or triggers are L and R, Start is Start, and Back is Select.";
constexpr const char* kSnesButtons = "the D-pad or left stick moves. The four buttons count by where they lie, as on the SNES controller: A is B, B is A, "
                                     "X is Y and Y is X. The shoulder buttons or triggers are L and R, Start is Start, and Back is Select.";
constexpr const char* kGenesisButtons = "the D-pad or left stick moves. X, A and B are A, B and C; the left shoulder button, Y and the right shoulder button are "
                                        "X, Y and Z. Start is Start, and Back is Mode.";
constexpr const char* kPlayStationButtons = "the D-pad or left stick moves. A is Cross, B is Circle, X is Square and Y is Triangle. The shoulder buttons are L1 and "
                                            "R1, the triggers L2 and R2, Start is Start, and Back is Select.";
constexpr const char* kDsButtons = "the D-pad or left stick is the D-pad. A, B, X, Y, L and R (also the triggers) and Start are the DS buttons of the same names, "
                                   "and Back is Select. The mouse is the finger on the lower screen: hold its left button down there to touch.";
#undef TWO_BUTTONS
#endif

constexpr RomConsole kConsoles[] = {
#ifndef __ANDROID__   // (the app can't play them yet)
    { "gb", "Game Boy", "core_gb", "gb", "GB", ".gb .gbc", 1, { 0.62f, 0.70f, 0.30f }, IsGameBoy, false,
      nullptr, nullptr, nullptr, kRomWhole, "", kGameBoyButtons },
    { "gbc", "Game Boy Color", "core_gb", "gb", "GBC", ".gb .gbc", 1, { 0.80f, 0.45f, 0.75f }, IsGameBoyColor, false,
      nullptr, nullptr, nullptr, kRomWhole, "", kGameBoyButtons },
    // (its settings are in [advance]: [GBA] is the GameCube link's section)
    { "gba", "Game Boy Advance", "core_gba", "advance", "GBA", ".gba", 1, { 0.42f, 0.36f, 0.72f }, IsAdvance, false,
      nullptr, nullptr, nullptr, kRomWhole, "", kAdvanceButtons },
    { "nes", "NES", "core_nes", "nes", "NES", ".nes", 2, { 0.75f, 0.25f, 0.25f }, IsNes, false,
      nullptr, nullptr, nullptr, kRomWhole, "", kGameBoyButtons },
    { "snes", "SNES", "core_snes", "snes", "SNES", ".sfc .smc", 2, { 0.55f, 0.45f, 0.75f }, IsSnes, false, nullptr, nullptr, SnesRefuse,
      kRomWhole, "", kSnesButtons },
    { "md", "Genesis", "core_md", "md", "MD", ".md .gen .bin", 2, { 0.35f, 0.45f, 0.80f }, IsGenesis, false, GenesisStart, GenesisInstead,
      nullptr, kRomWhole, "", kGenesisButtons },
    { "vb", "Virtual Boy", "core_vb", "vb", "VB", ".vb", 1, { 0.80f, 0.15f, 0.15f }, IsVirtualBoy, false, VirtualBoyStart,
      nullptr, nullptr, kRomWhole, "", kVirtualBoyButtons },
    // (programs by themselves, and discs: ps1/ps1_boot.h)
    { "ps1", "PlayStation", "core_ps1", "ps1", "PSX", ".psexe .ps-exe", 2, { 0.45f, 0.55f, 0.75f }, IsPlayStation, false,
      nullptr, nullptr, nullptr, kRomWhole, "", kPlayStationButtons, Ps1Disc<RomDisc> },
    { "nds", "Nintendo DS", "core_nds", "nds", "NDS", ".nds", 1, { 0.80f, 0.80f, 0.85f }, IsNds, false, nullptr, nullptr, NdsRefuse,
      nds_file::kLargest, "", kDsButtons, nullptr, nullptr, "nds.compiled" },
#endif
    {},
};

std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

bool HasExtension(const RomConsole& c, const fs::path& file)
{
    std::string ext = Utf8(file.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
    std::istringstream list(c.extensions);
    for (std::string e; list >> e;)
        if (e == ext) return true;
    return false;
}

// Whether a file is named like this console's games, and starts like one where that isn't enough
bool IsNamed(const RomConsole& c, const fs::path& file)
{
    if (!HasExtension(c, file)) return false;
    if (!c.starts) return true;
    uint8_t first[kRomStart];
    std::ifstream f(file, std::ios::binary);
    f.read((char*)first, sizeof(first));
    return c.starts(first, (size_t)f.gcount());
}

// "Legend of the Sky, The - Second Part (USA, Europe) (Rev 1)" as these files are usually named:
// the title "The Legend of the Sky - Second Part" and the region "USA, Europe"
void FromFileName(const fs::path& file, RomInfo& out)
{
    std::string s = Utf8(file.stem());
    if (s.find(' ') == std::string::npos) std::replace(s.begin(), s.end(), '_', ' ');
    static const char* const kRegions[] = { "USA", "Europe", "Japan", "World", "Australia", "France", "Germany",
                                            "Italy", "Spain", "Korea", "Netherlands", "Sweden", "Brazil", "Asia" };
    for (size_t open = s.find('('); open != std::string::npos && out.region.empty(); open = s.find('(', open + 1))
    {
        const size_t close = s.find(')', open);
        if (close == std::string::npos) break;
        const std::string tag = s.substr(open + 1, close - open - 1);
        for (const char* r : kRegions)
            if (tag.compare(0, std::strlen(r), r) == 0 && (tag.size() == std::strlen(r) || tag[std::strlen(r)] == ',')) out.region = tag;
    }
    s.resize(std::min({ s.size(), s.find('('), s.find('[') }));
    for (const char* article : { ", The", ", A", ", An" })
    {
        const size_t at = s.find(article), end = at + std::strlen(article);
        if (at == std::string::npos || (end < s.size() && s[end] != ' ')) continue;
        s = std::string(article + 2) + " " + s.substr(0, at) + s.substr(end);
        break;
    }
    // (no line breaks or tabs: both go into the lists the hub keeps and the installed game's marker)
    for (std::string* line : { &s, &out.region })
        for (char& c : *line)
            if ((unsigned char)c < 0x20) c = ' ';
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    out.title = s;
}
}   // namespace

const RomConsole* RomConsole_At(size_t i)
{
    // (whether unfinished consoles are shown too)
    const char* v = std::getenv("RECOMP_UNFINISHED_CONSOLES");
    const bool all = v && v[0] == '1';
    for (const RomConsole& c : kConsoles)
        if (c.console && (all || !c.unfinished) && i-- == 0) return &c;   // (the i-th one that is shown)
    for (size_t k = 0; const LibraryConsole* c = LibraryConsole_At(k); k++)
        if ((all || !c->rom.unfinished) && i-- == 0) return &c->rom;
    return nullptr;
}

std::vector<std::string> Rom_Endings()
{
    std::vector<std::string> out;
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
    {
        std::istringstream list(c->extensions);
        for (std::string e; list >> e;)
            if (e.size() > 1 && std::find(out.begin(), out.end(), e.substr(1)) == out.end()) out.push_back(e.substr(1));   // (".gb": "gb")
    }
    for (const std::string& e : RomSet_DiscEndings())
        if (std::find(out.begin(), out.end(), e) == out.end()) out.push_back(e);
    return out;
}

const RomConsole* RomConsole_Of(const GameInfo* game)
{
    if (!game || !game->console || !game->core) return nullptr;
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (!std::strcmp(c->console, game->console) && !std::strcmp(c->core, game->core)) return c;
    return nullptr;
}

static bool IsOneFile(const fs::path& file)
{
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (IsNamed(*c, file)) return true;
    return false;
}
bool Rom_IsFile(const fs::path& file) { return IsOneFile(file) || RomSet_IsDisc(file); }

// The CRCs of the large files read through so far, by path: the library, the folder's name and the install each ask for one.
// (Rom_Copy makes its own from what it copies, so a file changed behind its date's back isn't installed under this one)
struct KnownCrc { uint64_t size; fs::file_time_type time; std::string crc; };
static std::mutex s_knownLock;
static std::map<fs::path, KnownCrc> s_known;

static bool ReadRom(const fs::path& file, RomInfo& out, std::string& error, std::vector<uint8_t>* contents, bool wantId, RomSet* set,
                    std::atomic<uint64_t>* done = nullptr, const std::atomic<bool>* cancel = nullptr)
{
    out = {};
    if (contents) contents->clear();
    if (set) *set = {};
    if (!IsOneFile(file) && RomSet_IsDisc(file)) return RomSet_ReadDisc(file, out, set, error);
    std::error_code ec, noTime;
    const fs::file_time_type time = fs::last_write_time(file, noTime);
    const uint64_t size = fs::file_size(file, ec);
    std::ifstream f(file, std::ios::binary);
    if (ec || !f)
    {
        error = "the file can't be read";
        return false;
    }
    // (what is larger than any game of its console isn't one, and says so: it isn't damaged, and nothing of it is read)
    const RomConsole* roomy = nullptr;
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (HasExtension(*c, file) && (!roomy || c->largest > roomy->largest)) roomy = c;
    const uint64_t largest = roomy ? roomy->largest : kRomWhole;
    if (size > largest)
    {
        error = std::format("this file has {} MB, and no {} is larger than {} MB", (size + (1u << 20) - 1) >> 20,
                            roomy ? std::string(roomy->name) + " game" : std::string("game"), largest >> 20);
        return false;
    }
    std::vector<uint8_t> rom((size_t)std::min(size, kRomWhole));
    if (!rom.empty() && !f.read((char*)rom.data(), (std::streamsize)rom.size()))
    {
        error = "the file can't be read";
        return false;
    }
    std::string named;
    const char* instead = nullptr;
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
    {
        if (!HasExtension(*c, file) || size > c->largest) continue;
        if (named.empty()) named = c->name;
        std::string header;
        if (!c->recognise(rom.data(), (size_t)size, header))
        {
            if (c->instead && !instead) instead = c->instead(rom.data(), (size_t)size);
            continue;
        }
        if (const char* why = c->refuse ? c->refuse(rom.data(), (size_t)size) : nullptr)
        {
            error = why;
            return false;
        }
        out.console = c;
        FromFileName(file, out);
        const int up = c->folder ? c->folder(file) : 0;
        if (up > 0 && c->program)
            if (const fs::path first = c->program(file); first.filename() != file.filename()) return ReadRom(first, out, error, contents, wantId, set, done, cancel);
        if (set && c->note && !up) set->note = c->note(file);
        bool inFolder = false;   // (its files are in `set`)
        if (wantId || up > 0 || (out.title.empty() && header.empty()))
        {
            const bool large = size > rom.size() && !noTime;
            std::string text;
            if (std::lock_guard lock(s_knownLock); large)
                if (const auto k = s_known.find(file); k != s_known.end() && k->second.size == size && k->second.time == time) text = k->second.crc;
            if (text.empty())
            {
                RomCrc32 crc;
                crc.Add(rom.data(), rom.size());
                if (done) *done += rom.size();
                bool stopped = false;
                if (!RomReadPieces(f, size - rom.size(), [&](const uint8_t* p, size_t n) {
                        if (cancel && *cancel) return stopped = true, false;
                        crc.Add(p, n);
                        if (done) *done += n;
                        return true;
                    }))
                {
                    out = {};
                    error = stopped ? "canceled" : "the file can't be read";
                    return false;
                }
                text = crc.Text();
                if (std::lock_guard lock(s_knownLock); large) s_known[file] = { size, time, text };
            }
            if (up > 0)
            {
                const RomInfo alone = out;
                const bool whole = RomSet_ReadFolder(*c, file, up, (uint32_t)std::strtoul(text.c_str(), nullptr, 16), header, out, set, error);
                if (!c->folderKeepsId) return whole;
                out = alone;
                if (!whole && set) *set = {}, set->note = "Only " + Utf8(file.filename()) + " was installed, without the files beside it: " + error + ".";
                error.clear();
                inFolder = whole;
            }
            out.id = c->idPrefix + text;
        }
        if (out.title.empty()) out.title = header.empty() ? out.id : header;
        if (contents && size == rom.size() && !inFolder) *contents = std::move(rom);
        return true;
    }
    if (instead) error = "this isn't a " + named + " game: it is " + instead;
    else error = "this isn't a " + (named.empty() ? std::string("game") : named + " game") + " file, or it is damaged";
    return false;
}

// A file's ending in small letters, with its dot
static std::string Ending(const fs::path& file)
{
    std::string ending = Utf8(GameFile_Name(file).extension());
    std::transform(ending.begin(), ending.end(), ending.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return ending;
}

// The first file that a .cue sheet names, looked for beside it; "": none
static fs::path CueTrack(const fs::path& cue)
{
    char text[1024];
    const std::string sheet(text, GameFile_Read(cue, 0, text, sizeof(text)));
    const size_t from = sheet.find('"'), to = from == std::string::npos ? from : sheet.find('"', from + 1);
    if (to == std::string::npos) return {};
    try
    {
        const std::string track = sheet.substr(from + 1, to - from - 1);
        return cue.parent_path() / fs::path(std::u8string(track.begin(), track.end())).filename();
    }
    catch (const std::exception&) { return {}; }   // (a name that isn't UTF-8)
}

// Whether a file is the image of a PlayStation disc, by the system's name in its volume descriptor (ISO 9660, sector 16):
// sectors of 2048 bytes, or whole ones of 2352 with their data at 24 (mode 2) or 16 (mode 1). PlayStation 2 discs have the
// same name there. A .cue sheet: whether the first file that it names, looked for beside it, is one
static bool IsPlayStationDisc(const fs::path& image)
{
    const auto named = [](const fs::path& file) {
        // (a list can name anything: a pipe would keep the program waiting)
        std::error_code ec;
        if (GameFile_Descriptor(file) < 0 && !fs::is_regular_file(file, ec)) return false;
        for (uint64_t at : { 16 * 2048, 16 * 2352 + 24, 16 * 2352 + 16 })
        {
            char d[40];   // (type 1, "CD001", version 1, a zero, then the name in 32 places)
            if (GameFile_Read(file, at, d, sizeof(d)) == sizeof(d) && !std::memcmp(d, "\1CD001\1", 7) && !std::memcmp(d + 8, "PLAYSTATION ", 12)) return true;
        }
        return false;
    };
    return named(image) || (Ending(image) == ".cue" && named(CueTrack(image)));
}

bool Rom_IsPlayStationDisc(const fs::path& file)
{
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (!std::strcmp(c->console, "ps1") && c->disc) return false;
    return IsPlayStationDisc(file);
}

std::string Rom_PlayStationDiscSays()
{
    // (a whole PlayStation disc is known by its row where discs can be opened)
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (!std::strcmp(c->console, "ps1") && c->disc)
        {
            // (a PlayStation 2 one too, where that console is: then there is nothing on this disc to start)
            for (size_t k = 0; const RomConsole* two = RomConsole_At(k); k++)
                if (!std::strcmp(two->console, "ps2") && two->disc)
                    return "this has the mark of a PlayStation or PlayStation 2 disc, but nothing on it that can be started: its image is damaged or not complete";
            return "this is a PlayStation 2 disc, which this RecompArch can't play, or a damaged PlayStation one";
        }
    return "this is a PlayStation or PlayStation 2 disc, and RecompArch can't play these discs yet, only PlayStation programs (.psexe, .ps-exe)";
}

const char* Rom_InsteadOfDisc(const uint8_t* first, size_t size)
{
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (const char* what = c->instead ? c->instead(first, size) : nullptr) return what;
    return nullptr;
}

void Rom_NameOf(const fs::path& file, RomInfo& out) { FromFileName(file, out); }

std::string Rom_Instead(const fs::path& file)
{
    // (named like a game: its console knows best, and may need more of the file than its start)
    if (Rom_IsFile(file))
    {
        RomInfo rom;
        std::string why;
        return Rom_Look(file, rom, why) ? std::string() : why;
    }
    uint8_t first[0x810] = {};
    const size_t size = GameFile_Read(file, 0, first, sizeof(first));
    const auto row = [](const RomConsole* c) { return *c->library ? LibraryConsole_Find(c->console) : nullptr; };
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (c->instead && (HasExtension(*c, file) || (row(c) && row(c)->insteadAnywhere)))
            if (const char* what = c->instead(first, size)) return std::string("this is ") + what;
    // (asked before the endings: other consoles' discs are .bin files too. One that a console here plays has been known above)
    if (IsPlayStationDisc(file)) return Rom_PlayStationDiscSays();
    const std::string ending = Ending(file);
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
    {
        const LibraryConsole* l = row(c);
        std::istringstream list(l ? l->otherFiles : "");
        for (std::string e; list >> e;)
            if (e == ending) return l->otherFilesSay;
    }
    return {};
}

RomUnsupported Rom_Unsupported(const fs::path& file)
{
    // (a disc ending alone says nothing yet: only the files that no console here has taken are asked about)
    if (IsOneFile(file)) return {};   // (a game of a console that is here, even one that can't be played: Rom_Instead)
    const std::string ending = Ending(file);
    const UnsupportedConsole* u = unsupported_consoles::Find(file, ending, ending == ".cue" ? CueTrack(file) : file);
    if (!u) return {};
    return { u->name, std::string("RecompArch can't play ") + u->name + " games yet." };
}

std::string Rom_RegionOf(const fs::path& file)
{
    RomInfo info;
    FromFileName(file, info);
    return info.region;
}

bool Rom_IsId(const std::string& id) { return RomConsole_OfId(id) != nullptr; }

const RomConsole* RomConsole_OfId(const std::string& id)
{
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (id.size() == std::strlen(c->idPrefix) + 8 && id.compare(0, std::strlen(c->idPrefix), c->idPrefix) == 0 &&
            std::all_of(id.end() - 8, id.end(), [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F'); }))
            return c;
    return nullptr;
}

std::string Rom_MarkerText(const RomInfo& rom)
{
    return rom.id + "\nconsole " + rom.console->console + "\ntitle " + rom.title + "\nregion " + rom.region + "\n";
}

bool Rom_ReadInstall(const fs::path& data, RomInfo& out)
{
    out = {};
    std::ifstream f(data / kReleaseMarker, std::ios::binary);
    std::string line, console;
    while (std::getline(f, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (out.id.empty()) out.id = line;
        else if (line.rfind("console ", 0) == 0) console = line.substr(8);
        else if (line.rfind("title ", 0) == 0) out.title = line.substr(6);
        else if (line.rfind("region ", 0) == 0) out.region = line.substr(7);
    }
    if (!Rom_IsId(out.id)) return false;
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (console == c->console) out.console = c;
    if (out.title.empty()) out.title = out.id;
    return out.console != nullptr;
}

bool Rom_Read(const fs::path& file, RomInfo& out, std::string& error, std::vector<uint8_t>* contents, RomSet* set, std::atomic<uint64_t>* done,
              const std::atomic<bool>* cancel)
{
    return ReadRom(file, out, error, contents, true, set, done, cancel);
}
bool Rom_Look(const fs::path& file, RomInfo& out, std::string& error) { return ReadRom(file, out, error, nullptr, false, nullptr); }

bool Rom_Copy(const fs::path& from, const fs::path& to, const std::string& id, std::atomic<uint64_t>* done, const std::atomic<bool>* cancel, std::string& error)
{
    std::error_code ec;
    const uint64_t size = fs::file_size(from, ec);
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    RomCrc32 crc;
    bool stopped = false;
    const bool all = !ec && in && RomReadPieces(in, size, [&](const uint8_t* p, size_t n) {
        if (cancel && *cancel) return stopped = true, false;
        crc.Add(p, n);
        out.write((const char*)p, (std::streamsize)n);
        if (done) *done += n;
        return (bool)out;
    });
    out.flush();
    if (stopped) error = "canceled";
    else if (!out) error = "writing " + Utf8(to) + " failed";
    else if (!all) error = "the file can't be read";
    else if (id.size() < 8 || crc.Text() != id.substr(id.size() - 8))
    {
        error = "the file changed while it was being installed";
        // (it may have its old size and time: the next try reads it again)
        std::lock_guard lock(s_knownLock);
        if (const auto k = s_known.find(from); k != s_known.end() && k->second.crc != crc.Text()) s_known.erase(k);
    }
    else return true;
    return false;
}

std::string Rom_CheckedLine(const fs::path& file)
{
    std::error_code size, time;
    const uint64_t bytes = fs::file_size(file, size);
    const auto written = fs::last_write_time(file, time);
    return size || time ? std::string() : std::format("checked {} {}", bytes, (long long)written.time_since_epoch().count());
}

// Takes Rom_CheckedLine's line out of an install's marker: the file turned out not to be the right one, so its size and time
// say nothing. Only a marker that could be read to its end and is this game's is written anew: without it the hub wouldn't know
// the game any more. (If it isn't, the next start believes size and time again)
static void ForgetChecked(const fs::path& marker, const std::string& id)
{
    std::string text, l;
    {
        std::ifstream in(marker, std::ios::binary);
        while (std::getline(in, l))
            if (l.rfind("checked ", 0) != 0) text += l + "\n";
        if (in.bad() || !in.eof() || text.rfind(id + "\n", 0) != 0) return;
    }
    fs::path tmp = marker;
    tmp += ".tmp";
    std::error_code ec;
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (out) fs::rename(tmp, marker, ec);
    if (!out || ec) fs::remove(tmp, ec);
}

bool Rom_CheckInstall(const fs::path& data, const std::string& id, bool& missing, std::string& problem, const RomFullCheck* full)
{
    std::error_code ec;
    if (!RomSet_MainOf(data).empty()) return RomSet_CheckInstall(data, missing, problem);
    missing = !fs::exists(data / kRetroGameFile, ec);
    if (missing)
    {
        problem = "this folder has no installed game in it; the game has to be installed first";
        return false;
    }
    const uint64_t size = fs::file_size(data / kRetroGameFile, ec);
    // (checked already: when it was installed, as its marker says, or since this program started; and what was found wrong)
    static std::mutex s_lock;
    static std::set<std::string> s_checked, s_damaged;
    const std::string changed = std::string(kRetroGameFile) + " has changed since the game was installed";
    const std::string line = !ec && size > kRomWhole ? Rom_CheckedLine(data / kRetroGameFile) : std::string();
    const std::string known = Utf8(data) + "\n" + id + "\n" + line;
    if (!line.empty() && !full)
    {
        {
            std::lock_guard lock(s_lock);
            if (s_damaged.count(known)) return problem = changed, false;
            if (s_checked.count(known)) return true;
        }
        std::ifstream marker(data / kReleaseMarker, std::ios::binary);
        std::string first, l;
        std::getline(marker, first);
        if (first == id)
            while (std::getline(marker, l))
                if (l == line) return true;
    }
    std::ifstream f(data / kRetroGameFile, std::ios::binary);
    RomCrc32 crc;
    if (ec || !f || !RomReadPieces(f, size, [&](const uint8_t* p, size_t n) {
            if (full && full->cancel) return false;
            crc.Add(p, n);
            if (full) full->done += n;
            return true;
        }))
    {
        problem = std::string(kRetroGameFile) + " can't be read";
        return false;
    }
    const bool right = id.size() >= 8 && crc.Text() == id.substr(id.size() - 8);
    if (!right) problem = changed;
    if (!line.empty())
    {
        std::lock_guard lock(s_lock);
        (right ? s_checked : s_damaged).insert(known);
        (right ? s_damaged : s_checked).erase(known);
        if (!right && full) ForgetChecked(data / kReleaseMarker, id);
    }
    return right;
}

fs::path Rom_MainFile(const fs::path& data)
{
    const std::string main = RomSet_MainOf(data);
    return data / (main.empty() ? fs::path(kRetroGameFile) : fs::path(std::u8string(main.begin(), main.end())).make_preferred());
}

fs::path Rom_ProgramFile(const fs::path& data)
{
    std::error_code ec;
    return fs::exists(data / kRomProgramFile, ec) ? data / kRomProgramFile : Rom_MainFile(data);
}
