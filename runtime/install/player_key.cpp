// SPDX-License-Identifier: GPL-3.0-or-later
#include "player_key.h"
#include "player_key_named.h"
#ifndef _WIN32
#include "../platform/self_path.h"
#endif
#include "../platform/utf8_path.h"

#ifdef __ANDROID__
#include "../platform/android/android.h"
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
// Each key's SHA-256. Only a hash: it tells a right key from a typo or the wrong file, and can't
// be turned back into the key.
constexpr PlayerKeyValue kWii[] = {
    { "wii_common", 16,
      { 0xde, 0x38, 0xae, 0xab, 0x4f, 0xe0, 0xc3, 0x6d, 0x82, 0x8a, 0x47, 0xe6, 0xfd, 0x31, 0x51, 0x00,
        0xe7, 0xce, 0x23, 0x4d, 0x3b, 0x00, 0xaa, 0x25, 0xe6, 0xad, 0x6f, 0x5f, 0xf2, 0x82, 0x4a, 0xf8 } },
};
constexpr PlayerKeyValue kXbox360[] = {
#ifdef RECOMP_KEY_TEST
    // tools/key_test only: a key the test makes up, so that a right key is tested too
    { "xbox360_executable", 16,
      { 0x12, 0x83, 0x8c, 0x5d, 0x68, 0xb5, 0x64, 0xb8, 0x4f, 0x38, 0x9f, 0x4b, 0x28, 0xc2, 0x99, 0x15,
        0x97, 0xd1, 0xec, 0x30, 0x2c, 0x67, 0x30, 0x5d, 0x74, 0x02, 0xa8, 0xbc, 0xe9, 0x46, 0x99, 0xb0 } },
#else
    { "xbox360_executable", 16,
      { 0xa0, 0xbd, 0x3f, 0x5f, 0x56, 0xad, 0xf2, 0xb0, 0x23, 0x8a, 0x27, 0x02, 0xc0, 0xc0, 0xcd, 0x85,
        0x48, 0xfb, 0x34, 0xb3, 0xdc, 0x19, 0x34, 0x59, 0x43, 0xdc, 0x01, 0x10, 0x10, 0x72, 0x3f, 0xe4 } },
#endif
};
// The 3DS key file's names (no values): the key scrambler's constant, the key X of the slots games are encrypted with
// (original, 7.x, New 3DS 9.3 and 9.6 methods), the slot that opens a package's title key and its six key Ys
constexpr const char* kN3dsNames[] = { "generator",    "slot0x2CKeyX", "slot0x25KeyX", "slot0x18KeyX", "slot0x1BKeyX",
                                       "slot0x3DKeyX", "common0",      "common1",      "common2",      "common3",
                                       "common4",      "common5",      nullptr };
// in PlayerKey's order
constexpr PlayerKeyInfo kKeys[] = {
    { "Wii common key", "wii_common.key", "Wii", "common key is needed", kWii, std::size(kWii) },
    { "Xbox 360 executable key", "xbox360_executable.key", "Xbox 360", "Xbox 360 executable key is needed", kXbox360, std::size(kXbox360) },
    // named values, no hash: the game is the check (psp_plain.h); the names are psp_plain's (PspPlain_KeyNames)
    { "PSP key file", "psp.key", "PSP", "PSP key file is needed", nullptr, 0, "psp_", true },
    // named values, no hash: the game is the check (ps3_plain.h); the names are ps3_plain's (Ps3Plain_KeyNames)
    { "PS3 key file", "ps3.key", "PS3", "PS3 key file is needed", nullptr, 0, "ps3_", true },
    // named values, no hash, like the PSP's (vita_plain.h; names: VitaPlain_KeyNames). Each game also brings its own
    // licence (game_licence.h); a game whose programs are already plain needs nothing, so no "decrypted copy" button
    { "Vita key file", "vita.key", "Vita", "Vita key file is needed", nullptr, 0, "vita_", false },
    // named values, no hash: the game is the check (n3ds_plain.h). The names 3DS key files already use (players have such a
    // file, "name=hex" lines); every other line of it is left out. Each is 16 bytes (N3dsPlain_KeyNames).
    { "3DS key file", "3ds.key", "3DS", "3DS key file is needed", nullptr, 0, nullptr, false, kN3dsNames },
    // named values, no hash: the game is the check (wiiu_plain.h; names: WiiuPlain_KeyNames)
    { "Wii U key file", "wiiu.key", "Wii U", "Wii U key file is needed", nullptr, 0, "wiiu_", false },
};
static_assert(std::size(kKeys) == std::size(kPlayerKeys), "a row for every PlayerKey");

// SHA-256 (FIPS 180-4), for the one 16-byte check above
void Sha256(const uint8_t* data, size_t len, uint8_t out[32])
{
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    // the message, padded: 0x80, zeros, and its length in bits (big-endian) to a 64-byte multiple
    std::vector<uint8_t> m(data, data + len);
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 7; i >= 0; i--) m.push_back((uint8_t)(bits >> (i * 8)));
    auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    for (size_t off = 0; off < m.size(); off += 64)
    {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)m[off + 4 * i] << 24 | (uint32_t)m[off + 4 * i + 1] << 16 | (uint32_t)m[off + 4 * i + 2] << 8 | m[off + 4 * i + 3];
        for (int i = 16; i < 64; i++)
        {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++)
        {
            uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
            uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        PlayerKey_Wipe(w, sizeof(w));
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 4; j++) out[i * 4 + j] = (uint8_t)(h[i] >> (24 - 8 * j));
    PlayerKey_Wipe(m.data(), m.size());   // (the message is a key)
}

// A key file is small: anything longer isn't one, and isn't read further (a disc image picked by
// mistake). False too for a folder and for a file that can't be read; never throws (reading through
// the stream's own read, which reports an error instead: a folder opens as a file on Linux).
constexpr size_t kMaxKeyFile = 64 << 10;

bool ReadKeyFile(const fs::path& p, KeyBytes& out)
{
    std::error_code ec;
    if (fs::is_directory(p, ec)) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.resize(kMaxKeyFile + 1);
    f.read((char*)out.data(), (std::streamsize)out.size());
    const size_t got = (size_t)f.gcount();
    if (f.bad() || got > kMaxKeyFile)
    {
        PlayerKey_Wipe(out.data(), out.size());
        out.clear();
        return false;
    }
    out.resize(got);
    return true;
}

int HexDigit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
}   // namespace

// (volatile: a plain memset of memory nobody reads again may be left out by the compiler)
void PlayerKey_Wipe(void* p, size_t size)
{
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (size--) *b++ = 0;
}

const PlayerKeyInfo& PlayerKey_Info(PlayerKey which) { return kKeys[(size_t)which]; }

size_t PlayerKey_Size(PlayerKey which)
{
    size_t n = 0;
    for (size_t i = 0; i < PlayerKey_Info(which).count; i++) n += PlayerKey_Info(which).values[i].size;
    return n;
}

bool PlayerKey_Named(PlayerKey which) { return PlayerKey_Info(which).prefix != nullptr || PlayerKey_Info(which).names != nullptr; }
bool PlayerKey_FileOnly(PlayerKey which) { return PlayerKey_Named(which) || PlayerKey_Info(which).count > 1; }

// The name a line is kept under: a prefix row keeps the names that start with its prefix, as they are; a names row those
// on its list in any letter case, spelled as the list has them. Empty: the line isn't kept.
static std::string KeptName(const PlayerKeyInfo& info, const std::string& name)
{
    if (info.names)
    {
        const auto same = [](char a, char b) { return std::tolower((unsigned char)a) == std::tolower((unsigned char)b); };
        for (const char* const* n = info.names; *n; n++)
            if (name.size() == std::strlen(*n) && std::equal(name.begin(), name.end(), *n, same)) return *n;
        return {};
    }
    const size_t length = info.prefix ? std::strlen(info.prefix) : 0;
    return info.prefix && name.compare(0, length, info.prefix) == 0 ? name : std::string();
}

// A names row's text with every other line left empty (so the line numbers stay), before any value is judged: the files
// players have for these hold more than such values ("[AES]", "note=text"), and none of that is a mistake.
static std::string ListedLines(const PlayerKeyInfo& info, const std::string& text)
{
    std::string out;
    out.reserve(text.size() + 1);   // (no copies left behind by growing)
    for (size_t at = 0; at < text.size();)
    {
        const size_t end = std::min(text.find('\n', at), text.size()), eq = text.find('=', at);
        if (eq < end)
        {
            size_t a = at == 0 && text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : at, b = eq;
            while (a < b && std::isspace((unsigned char)text[a])) a++;
            while (b > a && std::isspace((unsigned char)text[b - 1])) b--;
            if (!KeptName(info, text.substr(a, b - a)).empty()) out.append(text, at, end - at);
        }
        out += '\n';
        at = end + 1;
    }
    return out;
}

// A named key file's text -> its fixed form in out: only the lines KeptName keeps, sorted by that name, "<name> = <HEX>\n"
// each (the hex in capitals, nothing else). False with a sentence for the player when the text isn't "name = hex" lines,
// none of them is kept, or one name is there twice (in two letter cases) with different digits. Every copy of a value
// made here is wiped.
static bool ParseNamedRow(const PlayerKeyInfo& info, const std::string& text, KeyBytes& out, std::string& error)
{
    out.clear();
    NamedKeys keys;
    if (info.names)
    {
        std::string listed = ListedLines(info, text);
        const bool ok = listed.find('=') == std::string::npos || PlayerKey_ParseNamed(listed, keys, error);   // (none: below)
        PlayerKey_Wipe(listed.data(), listed.size());
        if (!ok) return false;
    }
    else if (!PlayerKey_ParseNamed(text, keys, error)) return false;
    std::map<std::string, const std::vector<uint8_t>*> kept;   // (pointers into keys: no copy of a value)
    size_t length = 0;
    for (auto& [name, value] : keys)
    {
        const std::string as = KeptName(info, name);
        if (as.empty()) continue;   // another console's or an unknown line: not kept
        auto [it, added] = kept.emplace(as, &value);
        if (!added)
        {
            if (*it->second == value) continue;
            PlayerKey_WipeNamed(keys);
            error = "The value " + as + " is in the file twice, with different digits.";
            return false;
        }
        length += as.size() + 3 + value.size() * 2 + 1;
    }
    if (length == 0)
    {
        PlayerKey_WipeNamed(keys);
        error = std::string("That file doesn't hold ") + info.console + " keys. It needs a line for each: name = hex digits.";
        return false;
    }
    out.reserve(length);   // (exactly: no copies left behind by growing)
    auto digit = [](unsigned v) { return (uint8_t)(v < 10 ? '0' + v : 'A' + v - 10); };
    for (auto& [name, value] : kept)
    {
        out.insert(out.end(), name.begin(), name.end());
        for (char c : std::string_view(" = ")) out.push_back((uint8_t)c);
        for (uint8_t b : *value) { out.push_back(digit(b >> 4)); out.push_back(digit(b & 15)); }
        out.push_back('\n');
    }
    PlayerKey_WipeNamed(keys);
    return true;
}

// Exactly size bytes of hex digits; spaces, dashes, colons, line ends and a 0x prefix between them
static bool ParseHex(const char* text, size_t length, size_t size, KeyBytes& out)
{
    const size_t start = out.size();
    int high = -1;
    for (size_t i = 0; i < length; i++)
    {
        const char c = text[i];
        if (c == '0' && high < 0 && i + 1 < length && (text[i + 1] == 'x' || text[i + 1] == 'X')) { i++; continue; }
        const int digit = HexDigit(c);
        if (digit < 0)
        {
            if (c != ' ' && c != '-' && c != ':' && c != '\t' && c != '\r' && c != '\n') return false;
            continue;
        }
        if (high < 0) { high = digit; continue; }
        if (out.size() - start == size) return false;   // too many
        out.push_back((uint8_t)(high << 4 | digit));
        high = -1;
    }
    return high < 0 && out.size() - start == size;
}

bool PlayerKey_Parse(PlayerKey which, const std::string& text, KeyBytes& out)
{
    const PlayerKeyInfo& info = PlayerKey_Info(which);
    if (PlayerKey_Named(which))
    {
        std::string error;
        return ParseNamedRow(info, text, out, error);
    }
    out.clear();
    out.reserve(PlayerKey_Size(which) + 1);   // (no copies left behind by growing)
    if (info.count == 1) return ParseHex(text.data(), text.size(), info.values[0].size, out);
    // several values: "<name> = <hex digits>" lines in any order, others ignored
    for (size_t i = 0; i < info.count; i++)
    {
        bool found = false;
        for (size_t at = 0; at < text.size() && !found;)
        {
            const size_t end = std::min(text.find('\n', at), text.size()), eq = text.find('=', at);
            if (eq < end)
            {
                std::string name = text.substr(at, eq - at);
                std::erase_if(name, [](unsigned char c) { return std::isspace(c) != 0; });
                found = name == info.values[i].name && ParseHex(text.data() + eq + 1, end - eq - 1, info.values[i].size, out);
            }
            at = end + 1;
        }
        if (!found) return false;
    }
    return true;
}

// A key file read as text (false: it couldn't be read, or is too big). Windows' Notepad can put a mark in front (UTF-8)
// or write two bytes a character (UTF-16, little-endian). raw: the file's bytes, for a key file that holds them.
static bool ReadKeyText(const fs::path& file, KeyBytes& raw, std::string& text)
{
    if (!ReadKeyFile(file, raw)) return false;
    text.reserve(raw.size());
    if (raw.size() >= 2 && raw[0] == 0xFF && raw[1] == 0xFE)
        for (size_t i = 2; i + 1 < raw.size(); i += 2) text += raw[i + 1] ? '?' : (char)raw[i];
    else
    {
        // (by address: from two iterators over bytes, Microsoft's library makes a string beside it first, which nobody overwrites)
        const size_t mark = raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF ? 3 : 0;
        text.assign((const char*)raw.data() + mark, raw.size() - mark);
    }
    return true;
}

bool PlayerKey_ParseFile(PlayerKey which, const fs::path& file, KeyBytes& out)
{
    KeyBytes b;
    std::string text;
    if (!ReadKeyText(file, b, text)) return false;
    bool ok;
    // the usual key file: the bytes themselves (never a named key file: that is always text, whatever its size)
    if (!PlayerKey_Named(which) && b.size() == PlayerKey_Size(which))
    {
        out = b;
        ok = true;
    }
    else ok = PlayerKey_Parse(which, text, out);   // a text file with the hex, or the named lines
    PlayerKey_Wipe(text.data(), text.size());
    PlayerKey_Wipe(b.data(), b.size());
    return ok;
}

std::string PlayerKey_ParseMessage(PlayerKey which, const fs::path& file)
{
    const PlayerKeyInfo& info = PlayerKey_Info(which);
    const size_t size = PlayerKey_Size(which);
    KeyBytes b, out;
    std::string text, error;
    if (!ReadKeyText(file, b, text)) error = "That file couldn't be read, or is too big for a key file.";
    else if (PlayerKey_Named(which)) { if (ParseNamedRow(info, text, out, error)) error.clear(); }
    else if (info.count > 1) error = "That file doesn't hold these keys.";
    else error = "That isn't a key: a key file holds " + std::to_string(size) + " bytes, or type " + std::to_string(size * 2) + " hex digits.";
    PlayerKey_Wipe(text.data(), text.size());
    PlayerKey_Wipe(b.data(), b.size());
    PlayerKey_Wipe(out.data(), out.size());
    return error;
}

bool PlayerKey_Check(PlayerKey which, const KeyBytes& key)
{
    if (PlayerKey_Named(which))
    {
        // no hash: only the form. It must be exactly the fixed form ParseNamedRow writes (so nothing but the
        // prefix's lines is ever stored), with at least one value.
        KeyBytes again;
        std::string text(key.begin(), key.end()), error;
        const bool ok = ParseNamedRow(PlayerKey_Info(which), text, again, error) && again == key;
        PlayerKey_Wipe(text.data(), text.size());
        PlayerKey_Wipe(again.data(), again.size());
        return ok;
    }
    uint8_t h[32];
    if (key.size() != PlayerKey_Size(which)) return false;
    size_t at = 0;
    for (size_t i = 0; i < PlayerKey_Info(which).count; i++)
    {
        const PlayerKeyValue& v = PlayerKey_Info(which).values[i];
        Sha256(key.data() + at, v.size, h);
        if (memcmp(h, v.sha256, 32) != 0) return false;
        at += v.size;
    }
    return true;
}

// the program's own folder (the installer tool, recomparch_install, sits next to it too). The
// Android app: its own folder (the process is Android's app_process in /system/bin, which
// nothing may write to)
static fs::path ExeDir()
{
#if defined(__ANDROID__)
    return Android_AppDir();
#elif defined(_WIN32)
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return n ? fs::path(std::wstring(buf, n)).parent_path() : fs::current_path();
#else
    const fs::path p = Platform_SelfPath();
    return p.empty() ? fs::current_path() : p.parent_path();
#endif
}

static fs::path s_folder;   // PlayerKey_SetFolder's; empty: the program's own

void PlayerKey_SetFolder(const fs::path& folder) { s_folder = folder; }

fs::path PlayerKey_Path(PlayerKey which) { return (s_folder.empty() ? ExeDir() : s_folder) / "keys" / PlayerKey_Info(which).file; }

// (PlayerKey_Save writes the bytes; a key file put there by hand may be the hex as text, as
// the key is often written down: both are read, as when picking a key file)
bool PlayerKey_Load(PlayerKey which, KeyBytes& out)
{
    return RECOMP_PLAYER_KEYS && PlayerKey_ParseFile(which, PlayerKey_Path(which), out) && PlayerKey_Check(which, out);
}

bool PlayerKey_Have(PlayerKey which)
{
    KeyBytes k;
    const bool have = PlayerKey_Load(which, k);
    PlayerKey_Wipe(k.data(), k.size());
    return have;
}

bool PlayerKey_Supported() { return RECOMP_PLAYER_KEYS; }

// PlayerKey_SetValueCheck's, a slot per PlayerKey (zero before any module sets one: constant-initialised, so a module's
// static initialiser may set it whatever order the files start in)
static PlayerKeyValueCheck s_valueCheck[std::size(kPlayerKeys)];

void PlayerKey_SetValueCheck(PlayerKey which, PlayerKeyValueCheck check) { s_valueCheck[(size_t)which] = check; }

bool PlayerKey_Save(PlayerKey which, const KeyBytes& key, std::string& error)
{
    if (!PlayerKey_Supported())
    {
        error = "This version of the program doesn't read encrypted games.";
        return false;
    }
    if (!PlayerKey_Check(which, key))
    {
        error = std::string("That isn't the ") + PlayerKey_Info(which).name + ".";
        return false;
    }
    if (PlayerKeyValueCheck check = s_valueCheck[(size_t)which]; check && PlayerKey_Named(which))
    {
        // the module's own check of the values (a value of the wrong size is refused here, not first at a game)
        NamedKeys values;
        std::string text(key.begin(), key.end()), parse;
        bool ok = PlayerKey_ParseNamed(text, values, parse);   // (always: PlayerKey_Check took the fixed form)
        if (!ok) error = std::string("That isn't the ") + PlayerKey_Info(which).name + ".";
        else ok = check(values, error);
        PlayerKey_Wipe(text.data(), text.size());
        PlayerKey_WipeNamed(values);
        if (!ok) return false;
    }
    const fs::path to = PlayerKey_Path(which);
    fs::path part = to;
    part += ".new";   // written in full beside the old key file first, then put in its place
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    bool written;
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
#ifndef _WIN32
        // only the player's own account reads it (set before the key goes in; only on the file just opened, never on
        // something else of that name, such as a folder)
        if (f.is_open()) fs::permissions(part, fs::perms::owner_read | fs::perms::owner_write, ec);
#endif
        written = f.write((const char*)key.data(), (std::streamsize)key.size()) && (f.close(), (bool)f);
    }
    if (written) fs::rename(part, to, ec);   // (replaces the old file in one step, on Windows too)
    if (!written || ec)
    {
        fs::remove(part, ec);
        error = "It couldn't be saved to " + PathShown(to) + ".";
        return false;
    }
    return true;
}

std::string PlayerKey_NeededError(PlayerKey which, const std::string& what)
{
    if (!RECOMP_PLAYER_KEYS) return what + " is encrypted, which this version of the program doesn't read.";
    return what + " is encrypted: the " + PlayerKey_Info(which).name + " is needed.";
}

std::string PlayerKey_ShownError(const std::string& error)
{
    for (PlayerKey k : kPlayerKeys)   // (each key's "missing" words are its own: no row's are part of another's)
        if (error.find(PlayerKey_Info(k).missing) != std::string::npos)
            return PlayerKey_NeededError(k, std::string("This ") + PlayerKey_Info(k).console + " game");
    return error;
}

bool PlayerKey_IsMissingError(const std::string& error, PlayerKey* which)
{
    if (!RECOMP_PLAYER_KEYS) return false;
    for (PlayerKey k : kPlayerKeys)
        if (error.find(PlayerKey_Info(k).missing) != std::string::npos)
        {
            if (which) *which = k;
            return true;
        }
    return false;
}
