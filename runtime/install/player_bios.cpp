// SPDX-License-Identifier: GPL-3.0-or-later
// player_bios.cpp: see player_bios.h.
#include "player_bios.h"
#include "retro_mesen/pce_card.h"
#include "player_key.h"

#include <algorithm>
#include <fstream>
#include <string_view>

namespace fs = std::filesystem;

namespace
{
constexpr size_t kSystemCardBytes = 256 * 1024;

// The line with which a console's ROM names its version, and its last letter the region ("... 4.5 05/25/00 A"): nocash's public
// "PlayStation Specifications", chapter "BIOS Versions". A file without it is just as good, only its region isn't known
void ReadVersion(const std::vector<uint8_t>& b, PlayerBiosInfo& info)
{
    constexpr std::string_view kLine = "System ROM Version ";
    info.name = "region not given";
    const std::string_view all((const char*)b.data(), b.size());
    const size_t at = all.find(kLine);
    if (at == all.npos) return;
    std::string_view line = all.substr(at + kLine.size(), 40);
    line = line.substr(0, std::min(line.find_first_of(std::string_view("\0\r\n", 3)), line.size()));
    while (!line.empty() && line.back() == ' ') line.remove_suffix(1);
    const std::string_view version = line.substr(0, std::min(line.find_first_not_of("0123456789."), line.size()));
    if (line.size() < 2 || line[line.size() - 2] != ' ') return;
    const char* name = nullptr;
    if (line.back() == 'A') info.region = BiosRegion::America, name = "America";
    if (line.back() == 'E') info.region = BiosRegion::Europe, name = "Europe";
    if (line.back() == 'J') info.region = BiosRegion::Japan, name = "Japan";
    if (name) info.name = std::string(name) + (version.empty() ? "" : ", version " + std::string(version));
}
constexpr BiosRegion kRegions[] = { BiosRegion::America, BiosRegion::Europe, BiosRegion::Japan, BiosRegion::Other };

// Whether the console's processor could begin with these instructions: every one of the first 16 is of a kind it has, and the
// first isn't an empty one. Tells a BIOS from other files of the same size, not a good one from a damaged one
bool StartsAsProgram(const std::vector<uint8_t>& b)
{
    constexpr uint64_t kKinds = 0x040F'4F7F'0005'FFFFull;   // the main opcodes 0 to 16, 18, 32 to 38, 40 to 43, 46, 48 to 51, 58
    for (size_t i = 0; i < 16; i++)
        if (!(kKinds >> (b[4 * i + 3] >> 2) & 1)) return false;
    return b[0] || b[1] || b[2] || b[3];
}

bool ReadBios(const fs::path& file, std::vector<uint8_t>& bytes, PlayerBiosInfo& info, std::string& why)
{
    std::error_code ec;
    const bool plain = fs::is_regular_file(file, ec);   // (a pipe would keep the program waiting)
    const uint64_t size = plain ? fs::file_size(file, ec) : 0;
    if (!plain || ec) return why = "The file can't be read.", false;
    if (size != kPlayerBiosBytes)
    {
        why = "That isn't a PlayStation BIOS file: it has " + std::to_string(size) + " bytes, and one has " + std::to_string(kPlayerBiosBytes) + " (512 KB).";
        return false;
    }
    bytes.resize(kPlayerBiosBytes);
    std::ifstream f(file, std::ios::binary);
    if (!f.read((char*)bytes.data(), (std::streamsize)bytes.size())) return why = "The file can't be read.", false;
    return PlayerBios_Check(bytes, info, why);
}
// Puts a checked file into keys/: written beside the old one in full, then put in its place, as player_key.cpp does
bool Keep(const fs::path& to, const std::vector<uint8_t>& bytes, std::string& said)
{
    fs::path part = to;
    part += ".new";
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    bool written;
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
#ifndef _WIN32
        if (f.is_open()) fs::permissions(part, fs::perms::owner_read | fs::perms::owner_write, ec);
#endif
        written = f.write((const char*)bytes.data(), (std::streamsize)bytes.size()) && (f.close(), (bool)f);
    }
    ec.clear();
    if (written) fs::rename(part, to, ec);
    if (written && !ec) return true;
    fs::remove(part, ec);
    said = "It couldn't be saved in RecompArch's keys folder.";
    return false;
}

// A file that may be a System Card, whole; false: it isn't there, or has another size
bool ReadCard(const fs::path& file, std::vector<uint8_t>& bytes, std::string& why)
{
    std::error_code ec;
    const uint64_t size = fs::is_regular_file(file, ec) ? fs::file_size(file, ec) : 0;
    if (ec || !size) return why = "That file can't be read.", false;
    if (size != kSystemCardBytes && size != kSystemCardBytes + PCE_HEADER)
        return why = "That isn't a System Card file: it has " + std::to_string(size) + " bytes, and one has " + std::to_string(kSystemCardBytes) + " (256 KB).", false;
    bytes.resize((size_t)size);
    std::ifstream f(file, std::ios::binary);
    if (!f.read((char*)bytes.data(), (std::streamsize)bytes.size())) return why = "That file can't be read.", false;
    return SystemCard_Check(bytes, why);
}
}   // namespace

bool PlayerBios_Check(const std::vector<uint8_t>& bytes, PlayerBiosInfo& info, std::string& why)
{
    info = {};
    if (bytes.size() != kPlayerBiosBytes) return why = "That isn't a PlayStation BIOS file: one has exactly 512 KB.", false;
    if (!StartsAsProgram(bytes)) return why = "That isn't a PlayStation BIOS file: it has the right size, but no program for the console at its start.", false;
    ReadVersion(bytes, info);
    return true;
}

fs::path PlayerBios_Path(BiosRegion region)
{
    constexpr const char* kFiles[] = { "ps1-bios-america.bin", "ps1-bios-europe.bin", "ps1-bios-japan.bin", "ps1-bios-other.bin" };
    return PlayerKey_Path(PlayerKey::Wii).parent_path() / kFiles[(size_t)region];
}

bool PlayerBios_Add(const fs::path& file, std::string& said)
{
    std::vector<uint8_t> bytes;
    PlayerBiosInfo info;
    if (!ReadBios(file, bytes, info, said)) return false;
    if (!Keep(PlayerBios_Path(info.region), bytes, said)) return false;
    said = "Added (" + info.name + ").";
    return true;
}

std::vector<PlayerBiosInfo> PlayerBios_Have()
{
    std::vector<PlayerBiosInfo> have;
    std::vector<uint8_t> bytes;
    for (const BiosRegion r : kRegions)
    {
        PlayerBiosInfo info;
        std::string why;
        std::error_code ec;
        if (fs::exists(PlayerBios_Path(r), ec) && ReadBios(PlayerBios_Path(r), bytes, info, why)) have.push_back(info);
    }
    return have;
}

bool PlayerBios_Ask(const std::string& letters, bool have, const std::string& use, const std::string& ask)
{
    return !letters.empty() && !have && use != "never" && ask != "0" && ask != "false";
}

bool PlayerBios_Load(const std::string& letters, std::vector<uint8_t>& bytes, std::string& said)
{
    const BiosRegion want = letters == "SCEA" ? BiosRegion::America : letters == "SCEE" ? BiosRegion::Europe : letters == "SCEI" ? BiosRegion::Japan : BiosRegion::Other;
    int best = 0;   // (what a file is, its contents say, not the name it has in the folder)
    std::vector<uint8_t> b;
    for (const BiosRegion r : kRegions)
    {
        PlayerBiosInfo info;
        std::string why;
        std::error_code ec;
        if (!fs::exists(PlayerBios_Path(r), ec)) continue;
        if (!ReadBios(PlayerBios_Path(r), b, info, why))
        {
            if (!best) said = "a BIOS file in the keys folder isn't used: " + why;
            continue;
        }
        const int fits = info.region == want ? 3 : info.region == BiosRegion::Other ? 2 : 1;
        if (fits <= best) continue;
        best = fits;
        bytes = b;
        said = "the player's BIOS file: " + info.name + (fits == 1 ? " (not the disc's region)" : "");
    }
    return best > 0;
}

bool SystemCard_Check(const std::vector<uint8_t>& bytes, std::string& why)
{
    PceCard card;
    const char* no = "";
    if ((bytes.size() != kSystemCardBytes && bytes.size() != kSystemCardBytes + PCE_HEADER) || !pce_card_read(bytes.data(), bytes.size(), &card, &no))
        return why = "That isn't a System Card file: one is a TurboGrafx-16 or PC Engine card of 256 KB.", false;
    // (the calls are at E000, E003, E006, ..., as the kits for homebrew list them; a game's card has something else there)
    bool jumps = true;
    for (int i = 0; i < 16; i++) jumps = jumps && card.bytes[i * 3] == 0x4C;
    pce_card_free(&card);
    if (!jumps) why = "That is a game's card, not a System Card.";
    return jumps;
}
fs::path SystemCard_Path() { return PlayerKey_Path(PlayerKey::Wii).parent_path() / "pce-system-card.pce"; }
bool SystemCard_Add(const fs::path& file, std::string& said)
{
    std::vector<uint8_t> bytes;
    if (!ReadCard(file, bytes, said) || !Keep(SystemCard_Path(), bytes, said)) return false;
    said = "Added.";
    return true;
}
bool SystemCard_Have()
{
    std::vector<uint8_t> bytes;
    std::string why;
    return ReadCard(SystemCard_Path(), bytes, why);
}
