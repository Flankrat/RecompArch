// SPDX-License-Identifier: GPL-3.0-or-later
// Wii U titles and disc images to decrypted folders at install (wiiu_plain.h). The layouts (disc header, partition
// table, volume headers, SI partition, FST, TMD, ticket, .wux) and the way the disc key's layer is read (DiscReadTable,
// DiscReadFile, ReadVolume) follow wudd, Copyright (C) 2016-2021 Maschell, GPL-3.0-or-later
// (github.com/wiiu-env/wudd, commit f06ecbfc4eba940b83db59999a10eb66644d6e72), rewritten here with bounds checks; the
// sources read hold no keys (that program asks the console for them). The hashed-content tree
// (H0 to H3), the FST's offset factor and the TMD's content flags were compared with Cemu's FST.cpp (MPL-2.0, commit
// c9f3f1b43562e819a393f1cc92ce877484aeb368; facts only). AES and SHA-1: wiiu_crypto.cpp. Details and what is
// unconfirmed: WIIU-KEYS-DESIGN.md.
#include "wiiu_plain.h"
#if RECOMP_PLAYER_KEYS
#include "wiiu_crypto.h"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <system_error>
#include <thread>

namespace fs = std::filesystem;

namespace
{
uint32_t Be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
[[maybe_unused]] uint16_t Be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
[[maybe_unused]] uint64_t Be64(const uint8_t* p) { return (uint64_t)Be32(p) << 32 | Be32(p + 4); }
uint32_t Le32(const uint8_t* p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }
[[maybe_unused]] uint64_t Le64(const uint8_t* p) { return (uint64_t)Le32(p + 4) << 32 | Le32(p); }

// Paths as UTF-8 and back: path::string() throws on Windows for a name its code page can't hold
std::string U8(const fs::path& p)
{
    const std::u8string s = p.u8string();
    return std::string((const char*)s.data(), s.size());
}
fs::path FromU8(const std::string& s) { return fs::path(std::u8string((const char8_t*)s.data(), s.size())); }

std::string Lower(std::string s)
{
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// A file in folder whose name is name in any case (NUS downloads are seen as title.tmd and TITLE.TMD); empty: none
fs::path FindNamed(const fs::path& folder, const std::string& name)
{
    std::error_code ec;
    const fs::path direct = folder / FromU8(name);
    if (fs::is_regular_file(fs::symlink_status(direct, ec))) return direct;
    const std::string want = Lower(name);
    int seen = 0;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
    {
        if (++seen > 100000) break;
        if (Lower(U8(it->path().filename())) == want && fs::is_regular_file(it->symlink_status(ec))) return it->path();
    }
    return {};
}

// Reads at most max bytes of a regular file (no links); false if it's bigger, missing or unreadable. One block of the
// file's size and no stream buffer: it may be a key file, and the caller can wipe out and nothing else held it.
bool ReadSmall(const fs::path& f, size_t max, std::vector<uint8_t>& out)
{
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(f, ec))) return false;
    const uintmax_t n = fs::file_size(f, ec);
    if (ec || n > max) return false;
#ifdef _WIN32
    std::FILE* in = _wfopen(f.c_str(), L"rb");
#else
    std::FILE* in = std::fopen(f.c_str(), "rb");
#endif
    if (!in) return false;
    std::setvbuf(in, nullptr, _IONBF, 0);
    out.assign((size_t)n, 0);
    const bool ok = n == 0 || std::fread(out.data(), 1, (size_t)n, in) == n;
    std::fclose(in);
    if (!ok) WiiuPlain_Wipe(out.data(), out.size());
    return ok;
}

int Hex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

constexpr uint32_t kDiscIdMagic = 0xCC549EB9;   // the disc ID block at 0x10000, not encrypted
constexpr uint64_t kDiscIdAt = 0x10000;

// "WUX0" and the second magic (little-endian 0x1099D02E) at the start of a .wux
bool IsWuxHeader(const uint8_t* p) { return std::memcmp(p, "WUX0", 4) == 0 && Le32(p + 4) == 0x1099D02E; }

bool HasCode(const fs::path& folder)
{
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (Lower(U8(it->path().filename())) == "code" && it->is_directory(ec)) return true;
    return false;
}
}   // namespace

WiiuSource WiiuPlain_Detect(const fs::path& picked)
{
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(picked, ec);
    if (fs::is_directory(st))
    {
        if (HasCode(picked)) return WiiuSource::Plain;
        if (!FindNamed(picked, "title.tmd").empty() || !FindNamed(picked, "tmd").empty()) return WiiuSource::Nus;
        return WiiuSource::Unknown;
    }
    if (!fs::is_regular_file(st)) return WiiuSource::Unknown;
    std::ifstream in(picked, std::ios::binary);
    uint8_t head[8] = {};
    if (in.read((char*)head, 8) && IsWuxHeader(head)) return WiiuSource::Wux;
    uint8_t id[4] = {};
    in.clear();
    if (in.seekg((std::streamoff)kDiscIdAt) && in.read((char*)id, 4) && Be32(id) == kDiscIdMagic) return WiiuSource::Wud;
    return WiiuSource::Unknown;
}

void WiiuPlain_Wipe(void* p, size_t size)
{
    volatile uint8_t* v = (volatile uint8_t*)p;
    while (size--) *v++ = 0;
}

bool WiiuPlain_ReadDiscKeys(const fs::path& file, std::vector<std::array<uint8_t, 16>>& keys)
{
    for (auto& k : keys) WiiuPlain_Wipe(k.data(), 16);
    keys.clear();
    std::vector<uint8_t> data;
    if (!ReadSmall(file, 64 * 1024, data)) return false;
    if (data.size() == 16)
    {
        keys.emplace_back();
        std::memcpy(keys.back().data(), data.data(), 16);
    }
    else
    {
        // (all the room at once: a list that grows leaves old copies behind)
        keys.reserve(std::min<size_t>(4096, 1 + data.size() / 32));
        // text: per line, what stands before a '#', with spaces left out, must be exactly 32 hex digits
        size_t at = 0;
        while (at < data.size() && keys.size() < keys.capacity() && keys.size() < 4096)
        {
            size_t end = at;
            while (end < data.size() && data[end] != '\n' && data[end] != '\r') end++;
            char digits[32];
            size_t count = 0;
            bool ok = true;
            for (size_t i = at; i < end && data[i] != '#'; i++)
            {
                const char c = (char)data[i];
                if (c == ' ' || c == '\t') continue;
                if (Hex(c) < 0 || count >= 32) { ok = false; break; }
                digits[count++] = c;
            }
            if (ok && count == 32)
            {
                keys.emplace_back();
                for (int i = 0; i < 16; i++) keys.back()[i] = (uint8_t)(Hex(digits[2 * i]) << 4 | Hex(digits[2 * i + 1]));
            }
            WiiuPlain_Wipe(digits, sizeof digits);
            at = end + 1;
        }
    }
    WiiuPlain_Wipe(data.data(), data.size());
    return !keys.empty();
}

bool WiiuPlain_ReadKeyFile(const fs::path& file, NamedKeys& keys, std::string& error)
{
    PlayerKey_WipeNamed(keys);
    std::vector<uint8_t> data;
    if (!ReadSmall(file, 64 * 1024, data)) { error = "That key file can't be read."; return false; }
    // PlayerKey_ParseNamed judges the form, on a copy whose every digit after a '=' (or in a line without one, or in a
    // comment) is a 0: line numbers, names and counts are the file's, the values aren't
    struct Line
    {
        size_t from, equals, end;
    };
    std::vector<Line> lines;
    std::string masked;
    masked.reserve(data.size());
    for (size_t at = 0; at < data.size();)
    {
        Line l{ at, at, at };
        while (l.end < data.size() && data[l.end] != '\n') l.end++;
        while (l.equals < l.end && data[l.equals] != '=') l.equals++;
        size_t first = l.from;
        if (first == 0 && l.end >= 3 && std::memcmp(data.data(), "\xEF\xBB\xBF", 3) == 0) first = 3;
        while (first < l.end && std::isspace(data[first])) first++;
        const bool named = l.equals < l.end && data[first] != '#' && data[first] != ';';
        for (size_t i = l.from; i < l.end; i++)
            masked += (!named || i > l.equals) && Hex((char)data[i]) >= 0 ? '0' : (char)data[i];
        if (l.end < data.size()) masked += '\n';
        if (named)
        {
            l.from = first;
            lines.push_back(l);
        }
        at = l.end + 1;
    }
    NamedKeys form;
    bool ok = PlayerKey_ParseNamed(masked, form, error);
    for (const Line& l : lines)
    {
        if (!ok) break;
        size_t nameEnd = l.equals;
        while (nameEnd > l.from && std::isspace(data[nameEnd - 1])) nameEnd--;
        const std::string name((const char*)data.data() + l.from, nameEnd - l.from);
        std::vector<uint8_t> value(form[name].size());
        size_t digits = 0;
        for (size_t i = l.equals + 1; i < l.end; i++)
        {
            const int v = Hex((char)data[i]);
            if (v < 0 || digits / 2 >= value.size()) continue;
            value[digits / 2] = (uint8_t)(value[digits / 2] << 4 | v);
            digits++;
        }
        auto known = keys.find(name);
        if (known == keys.end()) keys.emplace(name, std::move(value));
        else if (known->second != value || digits != value.size() * 2)
        {
            error = "The value " + name + " is in the file twice, with different digits.";
            ok = false;
        }
        WiiuPlain_Wipe(value.data(), value.size());
    }
    if (ok) ok = WiiuPlain_CheckValues(keys, error);
    WiiuPlain_Wipe(data.data(), data.size());
    if (!ok) PlayerKey_WipeNamed(keys);
    return ok;
}

std::vector<std::pair<std::string, size_t>> WiiuPlain_KeyNames()
{
#if RECOMP_PLAYER_KEYS
    return { { "wiiu_common", 16 } };   // the console-wide value that opens every title's ticket
#else
    return {};
#endif
}

bool WiiuPlain_CheckValues(const NamedKeys& values, std::string& error)
{
    for (auto& [name, size] : WiiuPlain_KeyNames())
        if (values.count(name) && !PlayerKey_CheckNamedSize(values, name, size, error)) return false;
    return true;
}

#if RECOMP_PLAYER_KEYS
namespace
{
using wiiu_crypto::Aes128;
using wiiu_crypto::Sha1;
using wiiu_crypto::Wipe;

// Thrown inside, turned into a result at WiiuPlain_Install: what, and the sentence for the window
struct Fail
{
    WiiuOpen what;
    std::string message;
};
[[noreturn]] void Throw(WiiuOpen what, const std::string& message) { throw Fail{ what, message }; }
[[noreturn]] void Damaged(const std::string& part) { Throw(WiiuOpen::Damaged, "This Wii U game is damaged: " + part + "."); }

uint64_t Add(uint64_t a, uint64_t b, const char* what)
{
    if (b > UINT64_MAX - a) Damaged(what);
    return a + b;
}
uint64_t Mul(uint64_t a, uint64_t b, const char* what)
{
    if (a && b > UINT64_MAX / a) Damaged(what);
    return a * b;
}
std::string Hex8(uint32_t v)
{
    char b[9];
    std::snprintf(b, sizeof b, "%08X", v);
    return b;
}

constexpr size_t kChunk = 0x10000;   // the disc is decrypted in pieces of this size, and hashed contents are made of them
constexpr size_t kHashed = 0xFC00;   // the data of one hashed block (after 0x400 bytes of hashes)

// ---- the image: a .wud (one file or game_part1.wud, game_part2.wud, ...) or a .wux ----
class Image
{
public:
    virtual ~Image() = default;
    uint64_t Size() const { return m_size; }
    // n bytes at at; outside the image: damaged (a table pointed outside it)
    void Read(uint64_t at, void* dst, size_t n)
    {
        if (at > m_size || n > m_size - at) Damaged("a table points outside the disc image");
        ReadIn(at, (uint8_t*)dst, n);
    }
    // A range a table names, checked before any memory is taken for it
    void Require(uint64_t at, uint64_t n) const
    {
        if (at > m_size || n > m_size - at) Damaged("a table points outside the disc image");
    }

protected:
    virtual void ReadIn(uint64_t at, uint8_t* dst, size_t n) = 0;
    uint64_t m_size = 0;
};

void ReadFileAt(std::ifstream& f, uint64_t at, uint8_t* dst, size_t n)
{
    f.clear();
    if (!f.seekg((std::streamoff)at) || !f.read((char*)dst, (std::streamsize)n)) Damaged("the disc image can't be read");
}

class RawImage : public Image
{
public:
    RawImage(const fs::path& first, uint64_t limit)
    {
        // a split dump: <name>_part1.wud, then _part2.wud and on while they are there (each one file of the dump)
        std::vector<fs::path> names{ first };
        const std::string low = Lower(U8(first.filename()));
        const std::string tail = "_part1.wud";
        if (low.size() > tail.size() && low.compare(low.size() - tail.size(), tail.size(), tail) == 0)
        {
            const std::string stem = U8(first.filename()).substr(0, low.size() - tail.size());
            for (int i = 2; i <= 64; i++)
            {
                const fs::path next = FindNamed(first.parent_path(), stem + "_part" + std::to_string(i) + ".wud");
                if (next.empty()) break;
                names.push_back(next);
            }
        }
        for (const fs::path& n : names)
        {
            std::error_code ec;
            const uint64_t size = fs::file_size(n, ec);
            if (ec) Damaged("the disc image can't be read");
            m_parts.push_back({ std::make_unique<std::ifstream>(n, std::ios::binary), m_size, size });
            if (!*m_parts.back().file) Damaged("the disc image can't be read");
            m_size = Add(m_size, size, "the disc image's size");
        }
        if (m_size > limit) Damaged("the disc image is bigger than a Wii U disc");
    }

protected:
    void ReadIn(uint64_t at, uint8_t* dst, size_t n) override
    {
        for (Part& p : m_parts)
        {
            if (n == 0) return;
            if (at >= p.start + p.size) continue;
            const uint64_t within = at - p.start;
            const size_t take = (size_t)std::min<uint64_t>(n, p.size - within);
            ReadFileAt(*p.file, within, dst, take);
            at += take;
            dst += take;
            n -= take;
        }
        if (n) Damaged("the disc image is cut short");
    }

private:
    struct Part
    {
        std::unique_ptr<std::ifstream> file;
        uint64_t start, size;
    };
    std::vector<Part> m_parts;
};

// .wux: a header, then a table with one entry per sector of the disc (which stored sector holds it; equal sectors
// are stored once), then the stored sectors, the first at the next multiple of the sector size
class WuxImage : public Image
{
public:
    WuxImage(const fs::path& file, uint64_t limit) : m_file(file, std::ios::binary)
    {
        std::error_code ec;
        const uint64_t fileSize = fs::file_size(file, ec);
        uint8_t h[0x20];
        if (ec || !m_file || fileSize < sizeof h) Damaged("the .wux file's header");
        ReadFileAt(m_file, 0, h, sizeof h);
        if (!IsWuxHeader(h)) Damaged("the .wux file's header");
        m_sector = Le32(h + 8);
        m_size = Le64(h + 0x10);
        if (m_sector < 0x1000 || m_sector > 0x100000 || (m_sector & (m_sector - 1))) Damaged("the .wux file's sector size");
        if (m_size == 0 || m_size > limit) Damaged("the .wux file's disc size");
        const uint64_t count = (m_size + m_sector - 1) / m_sector;   // at most 25 GB / 4 KB: 6 million entries
        const uint64_t tableEnd = 0x20 + count * 4;
        m_data = (tableEnd + m_sector - 1) / m_sector * m_sector;
        if (m_data > fileSize) Damaged("the .wux file is cut short");
        const uint64_t stored = (fileSize - m_data) / m_sector;
        std::vector<uint8_t> raw((size_t)(count * 4));
        ReadFileAt(m_file, 0x20, raw.data(), raw.size());
        m_table.resize((size_t)count);
        for (size_t i = 0; i < m_table.size(); i++)
        {
            m_table[i] = Le32(raw.data() + 4 * i);
            if (m_table[i] >= stored) Damaged("the .wux file's sector table");
        }
    }

protected:
    void ReadIn(uint64_t at, uint8_t* dst, size_t n) override
    {
        while (n)
        {
            const uint64_t s = at / m_sector, within = at % m_sector;
            const size_t take = (size_t)std::min<uint64_t>(n, m_sector - within);
            ReadFileAt(m_file, m_data + (uint64_t)m_table[(size_t)s] * m_sector + within, dst, take);
            at += take;
            dst += take;
            n -= take;
        }
    }

private:
    std::ifstream m_file;
    uint32_t m_sector = 0;
    uint64_t m_data = 0;
    std::vector<uint32_t> m_table;
};

// ---- the disc key's layer ----
// CBC. Two working readers differ in which IV the first block after a 0x10000 edge of the disc takes, and the first
// block of a table or section; everything else is the same. Both are read, and what they hold decides (a magic, or in
// the end the contents' hashes):
//   Chunks (wudd):  decrypted in 0x10000-byte chunks from the disc's start; in a file of the SI partition each chunk's IV
//                   ends with (offset in its section >> 16), big-endian
//   Chained (Cemu): one chain from the start of the table (IV zero) or of the section (IV = its number)
enum class Reading { Chunks, Chained };

void DecryptChunk(Image& img, const Aes128& aes, uint64_t chunk, uint8_t iv[16], std::vector<uint8_t>& buf)
{
    buf.resize(kChunk);
    img.Read(chunk, buf.data(), kChunk);
    aes.CbcDecrypt(iv, buf.data(), buf.data(), kChunk);
}

std::vector<uint8_t> DiscReadTable(Image& img, const Aes128& aes, uint64_t at, size_t size, Reading reading)
{
    img.Require(at, ((uint64_t)size + 15) / 16 * 16);
    std::vector<uint8_t> out(size), buf;
    uint8_t iv[16] = {};
    if (size && at % kChunk && reading == Reading::Chunks) img.Read(at - 16, iv, 16);   // (= the chunk's chain up to here)
    size_t done = 0;
    while (done < size)
    {
        const size_t n = std::min(size - done, kChunk), whole = (n + 15) / 16 * 16;
        buf.resize(whole);
        img.Read(at + done, buf.data(), whole);
        aes.CbcDecrypt(iv, buf.data(), buf.data(), whole);
        std::memcpy(out.data() + done, buf.data(), n);
        done += n;
    }
    return out;
}

std::vector<uint8_t> DiscReadFile(Image& img, const Aes128& aes, uint64_t cluster, uint16_t section, uint64_t offset, size_t size,
                                  Reading reading)
{
    const uint64_t place = Add(cluster, offset, "a file's place on the disc");
    img.Require(place, size);
    std::vector<uint8_t> out(size), buf;
    size_t done = 0;
    if (reading == Reading::Chained)
    {
        uint8_t iv[16] = { (uint8_t)(section >> 8), (uint8_t)section };
        uint64_t at = place / 16 * 16;
        if (offset >= 16) img.Read(at - 16, iv, 16);
        while (done < size)
        {
            const size_t within = (size_t)(place + done - at), take = std::min(size - done, kChunk - within);
            const size_t whole = (within + take + 15) / 16 * 16;
            buf.resize(whole);
            img.Read(at, buf.data(), whole);
            aes.CbcDecrypt(iv, buf.data(), buf.data(), whole);
            std::memcpy(out.data() + done, buf.data() + within, take);
            done += take;
            at += whole;
        }
        return out;
    }
    while (done < size)
    {
        const uint64_t used = offset + done;
        const uint64_t pos = cluster + used;
        const uint64_t chunk = pos / kChunk * kChunk;
        uint8_t iv[16] = {};
        for (int i = 0; i < 8; i++) iv[8 + i] = (uint8_t)((used >> 16) >> (56 - 8 * i));
        DecryptChunk(img, aes, chunk, iv, buf);
        const size_t within = (size_t)(pos - chunk), take = std::min(size - done, kChunk - within);
        std::memcpy(out.data() + done, buf.data() + within, take);
        done += take;
    }
    return out;
}

constexpr uint64_t kContentsAt = 0x18000;      // the table of contents, the first part under the disc key
constexpr uint32_t kContentsMagic = 0xCCA6E67B;
constexpr uint32_t kVolumeMagic = 0xCC93A4F5;

// Whether this disc key opens the disc: the table of contents' first block, decrypted, starts with its magic
bool DiscKeyOpens(Image& img, const uint8_t key[16], Reading reading)
{
    uint8_t raw[32], plain[16];
    img.Read(kContentsAt - 16, raw, 32);
    Aes128 aes(key);
    aes.DecryptBlock(raw + 16, plain);
    if (reading == Reading::Chunks)
        for (int i = 0; i < 16; i++) plain[i] ^= raw[i];
    const bool ok = Be32(plain) == kContentsMagic;
    Wipe(plain, sizeof plain);
    return ok;
}
bool DiscKeyOpens(Image& img, const uint8_t key[16])
{
    return DiscKeyOpens(img, key, Reading::Chunks) || DiscKeyOpens(img, key, Reading::Chained);
}
}   // namespace
#endif

#if RECOMP_PLAYER_KEYS
namespace
{
// ---- the file table (FST): content 0 of a title, and the SI partition's table of a disc ----
struct FstFile
{
    std::string path;    // "code/app.xml", from the table's names (each checked)
    uint16_t section;    // the content (a title) or section (the SI partition) holding it
    uint64_t offset;     // in that content's data
    uint32_t size;
};
struct Fst
{
    std::vector<uint32_t> sectionAddress;   // in the volume's blocks (a disc's partitions)
    std::vector<std::string> dirs;          // "code", "content/a", ...
    std::vector<FstFile> files;
};

// A name the table may hold: one part of a path that is safe on every system
bool SafeName(const std::string& n)
{
    if (n.empty() || n.size() > 255 || n == "." || n == ".." || n.back() == '.' || n.back() == ' ') return false;
    for (size_t i = 0; i < n.size(); i++)
    {
        const unsigned char c = (unsigned char)n[i];
        if (c < 0x20 || c == 0x7F || std::strchr("/\\:*?\"<>|", c)) return false;
        if (c >= 0x80)   // valid UTF-8 only: 2 to 4 bytes, the shortest form, no surrogates, up to U+10FFFF
        {
            const int more = c >= 0xC2 && c <= 0xDF ? 1 : c >= 0xE0 && c <= 0xEF ? 2 : c >= 0xF0 && c <= 0xF4 ? 3 : -1;
            if (more < 0 || i + (size_t)more >= n.size()) return false;
            const unsigned char second = (unsigned char)n[i + 1];
            if ((c == 0xE0 && second < 0xA0) || (c == 0xED && second > 0x9F) || (c == 0xF0 && second < 0x90) || (c == 0xF4 && second > 0x8F))
                return false;
            for (int k = 1; k <= more; k++)
                if (((unsigned char)n[i + k] & 0xC0) != 0x80) return false;
            i += more;
        }
    }
    // the names Windows keeps for devices, with or without an extension or spaces before it ("con .txt")
    std::string base = Lower(n.substr(0, n.find('.')));
    while (!base.empty() && base.back() == ' ') base.pop_back();
    static const char* const kDevices[] = { "con", "prn", "aux", "nul", "conin$", "conout$" };
    for (const char* d : kDevices)
        if (base == d) return false;
    if (base.compare(0, 3, "com") == 0 || base.compare(0, 3, "lpt") == 0)
    {
        const std::string port = base.substr(3);   // a digit, or a superscript 1, 2 or 3
        if ((port.size() == 1 && port[0] >= '0' && port[0] <= '9') || port == "\xC2\xB9" || port == "\xC2\xB2" || port == "\xC2\xB3") return false;
    }
    return true;
}

Fst ParseFst(const std::vector<uint8_t>& d, const WiiuLimits& lim, const char* what)
{
    const std::string part = std::string(what) + "'s file table";
    if (d.size() < 0x20 || (Be32(d.data()) & 0xFFFFFF00) != 0x46535400) Damaged(part);
    const uint64_t blockSize = Be32(d.data() + 4);
    const uint64_t sections = Be32(d.data() + 8);
    if (blockSize == 0 || blockSize > 0x100000 || sections > 0x10000 || 0x20 + sections * 0x20 + 16 > d.size()) Damaged(part);
    Fst fst;
    for (uint64_t i = 0; i < sections; i++) fst.sectionAddress.push_back(Be32(d.data() + 0x20 + i * 0x20));
    const size_t root = (size_t)(0x20 + sections * 0x20);
    const uint64_t count = Be32(d.data() + root + 8);
    if (!(d[root] & 1) || count == 0 || count > lim.files || root + count * 16 > d.size()) Damaged(part);
    const size_t strings = (size_t)(root + count * 16);
    struct Dir
    {
        uint64_t end;
        std::string prefix;
    };
    std::vector<Dir> stack{ { count, "" } };
    std::set<std::string> seen;
    uint64_t pathBytes = 0;
    for (uint64_t i = 1; i < count; i++)
    {
        while (stack.size() > 1 && i >= stack.back().end) stack.pop_back();
        const uint8_t* e = d.data() + root + i * 16;
        const uint32_t nameAt = Be32(e) & 0x00FFFFFF;
        if (nameAt >= d.size() - strings) Damaged(part);
        const char* name = (const char*)d.data() + strings + nameAt;
        const size_t len = strnlen(name, d.size() - strings - nameAt);
        if (len == d.size() - strings - nameAt) Damaged(part);   // no end
        const std::string n(name, len);
        if (!SafeName(n)) Damaged(part);
        const std::string path = stack.back().prefix + n;
        pathBytes += path.size();
        if (path.size() > lim.path || pathBytes > lim.paths) Throw(WiiuOpen::TooBig, "This Wii U game's file names are too long.");
        if (!seen.insert(Lower(path)).second) Damaged(part);   // the same name twice (in any case)
        if (e[0] & 1)
        {
            const uint64_t next = Be32(e + 8);
            if (next <= i || next > stack.back().end) Damaged(part);   // folders must nest
            if (stack.size() > lim.depth) Throw(WiiuOpen::TooBig, "This Wii U game's folders are nested too deep.");
            fst.dirs.push_back(path);
            stack.push_back({ next, path + "/" });
        }
        else if (!(e[0] & 0x80))   // (0x80: an entry the table lists but holds no data for)
        {
            const uint16_t section = Be16(e + 14);
            if (section >= sections) Damaged(part);
            fst.files.push_back({ path, section, Mul(Be32(e + 4), blockSize, part.c_str()), Be32(e + 8) });
        }
    }
    return fst;
}

// ---- TMD and ticket ----
struct Content
{
    uint32_t id;
    uint16_t index, type;
    uint64_t size;
    uint8_t hash[20];
    bool Hashed() const { return (type & 0x0002) != 0; }
    bool Sha1() const { return (type & 0x2000) != 0; }   // else the TMD holds a SHA-256, which isn't read here
};
struct Tmd
{
    uint64_t titleId;
    std::vector<Content> contents;
    const Content* Index(uint16_t i) const
    {
        for (const Content& c : contents)
            if (c.index == i) return &c;
        return nullptr;
    }
};

Tmd ParseTmd(const std::vector<uint8_t>& d, const WiiuLimits& lim)
{
    if (d.size() < 0xB04) Damaged("the title's TMD is too short");
    Tmd t;
    t.titleId = Be64(d.data() + 0x18C);
    const size_t count = Be16(d.data() + 0x1DE);
    if (count == 0 || count > lim.contents || 0xB04 + count * 0x30 > d.size()) Damaged("the title's TMD lists no contents or too many");
    std::set<uint16_t> indexes;
    for (size_t i = 0; i < count; i++)
    {
        const uint8_t* p = d.data() + 0xB04 + i * 0x30;
        Content c{ Be32(p), Be16(p + 4), Be16(p + 6), Be64(p + 8), {} };
        std::memcpy(c.hash, p + 0x10, 20);
        if (!indexes.insert(c.index).second) Damaged("the title's TMD lists a content twice");
        t.contents.push_back(c);
    }
    if (!t.Index(0)) Damaged("the title's TMD has no file table");
    return t;
}

// The title key from the ticket: AES-CBC with the common key, IV = the title ID and 8 zero bytes
void TitleKey(const std::vector<uint8_t>& tik, const uint8_t common[16], uint8_t key[16], uint64_t& titleId)
{
    if (tik.size() < 0x1DC + 8) Damaged("the title's ticket is too short");
    titleId = Be64(tik.data() + 0x1DC);
    uint8_t iv[16] = {};
    std::memcpy(iv, tik.data() + 0x1DC, 8);
    std::memcpy(key, tik.data() + 0x1BF, 16);
    Aes128(common).CbcDecrypt(iv, key, key, 16);
}

// ---- where a title's contents come from ----
class ContentSource
{
public:
    virtual ~ContentSource() = default;
    virtual void ReadRaw(const Content& c, uint64_t at, uint8_t* dst, size_t n) = 0;   // encrypted bytes
    virtual std::vector<uint8_t> H3(const Content& c) = 0;                            // a hashed content's H3 list (empty: none has its hash)
    virtual void SetSections(const std::vector<uint32_t>&) {}                         // from the file table
};

// A NUS folder: <ID>.app, <ID>.h3 (any case)
class NusSource : public ContentSource
{
public:
    explicit NusSource(const fs::path& folder) : m_folder(folder) {}
    void ReadRaw(const Content& c, uint64_t at, uint8_t* dst, size_t n) override
    {
        if (!m_open || m_id != c.id)
        {
            const fs::path f = FindNamed(m_folder, Hex8(c.id) + ".app");
            if (f.empty()) Throw(WiiuOpen::PartMissing, "A part of this Wii U game is missing: " + Hex8(c.id) + ".app.");
            std::error_code ec;
            m_fileSize = fs::file_size(f, ec);
            m_file = std::ifstream(f, std::ios::binary);
            if (ec || !m_file) Throw(WiiuOpen::PartMissing, "A part of this Wii U game can't be read: " + Hex8(c.id) + ".app.");
            m_open = true;
            m_id = c.id;
        }
        if (at > m_fileSize || n > m_fileSize - at) Damaged(Hex8(c.id) + ".app is shorter than the TMD says");
        ReadFileAt(m_file, at, dst, n);
    }
    std::vector<uint8_t> H3(const Content& c) override
    {
        const fs::path f = FindNamed(m_folder, Hex8(c.id) + ".h3");
        std::vector<uint8_t> h3;
        if (f.empty()) Throw(WiiuOpen::PartMissing, "A part of this Wii U game is missing: " + Hex8(c.id) + ".h3.");
        if (!ReadSmall(f, 1 << 20, h3)) Damaged(Hex8(c.id) + ".h3");
        return h3;
    }

private:
    fs::path m_folder;
    std::ifstream m_file;
    uint64_t m_fileSize = 0;
    uint32_t m_id = 0;
    bool m_open = false;
};

// What a partition's volume header says. Its H3 lists: an offset for each at the start, each running to the next or to
// the end. Which list is whose isn't known for sure, so a content's list is the one whose SHA-1 its TMD entry holds.
struct Volume
{
    uint64_t blockSize = 0, fstAt = 0, fstSize = 0;
    std::vector<uint8_t> lists;
    struct List
    {
        uint32_t from, to;
        std::array<uint8_t, 20> hash;
    };
    std::vector<List> h3;
};

// A game partition (GM...) of a disc: content 0 at the volume's file table, the others where the title's file table's
// sections say (in the volume's blocks)
class GmSource : public ContentSource
{
public:
    GmSource(Image& img, uint64_t volume, const Volume& v) : m_img(img), m_volume(volume), m_v(v) {}
    void ReadRaw(const Content& c, uint64_t at, uint8_t* dst, size_t n) override
    {
        uint64_t base = m_v.fstAt;
        if (c.index != 0)
        {
            if (c.index >= m_sections.size()) Damaged("the game partition has no place for content " + Hex8(c.id));
            base = Mul(m_sections[c.index], m_v.blockSize, "a content's place");
        }
        m_img.Read(Add(Add(m_volume, base, "a content's place"), at, "a content's place"), dst, n);
    }
    std::vector<uint8_t> H3(const Content& c) override
    {
        const uint8_t* all = m_v.lists.data();
        for (const Volume::List& l : m_v.h3)
            if (l.to > l.from && std::memcmp(l.hash.data(), c.hash, 20) == 0) return std::vector<uint8_t>(all + l.from, all + l.to);
        // (or one with something after its entries: the two that the known readers would take)
        const uint64_t need = (c.size / kChunk + 4095) / 4096 * 20;
        for (size_t i = c.index; i <= (size_t)c.index + 1 && i < m_v.h3.size(); i++)
            for (uint64_t n : { need, need + 20 })
            {
                const Volume::List& l = m_v.h3[i];
                uint8_t digest[20];
                if (n > l.to - l.from) continue;
                Sha1::Of(all + l.from, (size_t)n, digest);
                if (std::memcmp(digest, c.hash, 20) == 0) return std::vector<uint8_t>(all + l.from, all + l.from + n);
            }
        return {};
    }
    void SetSections(const std::vector<uint32_t>& s) override { m_sections = s; }

private:
    Image& m_img;
    uint64_t m_volume;
    const Volume& m_v;
    std::vector<uint32_t> m_sections;
};
}   // namespace
#endif

#if RECOMP_PLAYER_KEYS
namespace
{
// ---- decrypting a content and checking it against the TMD ----
[[noreturn]] void NoMatch(const Content& c, const std::string& part)
{
    if (!c.Sha1()) Throw(WiiuOpen::Refused, "This Wii U title is checked in a way this version of the program doesn't read (SHA-256).");
    Damaged(part);
}
// sink(offset in the content's data, bytes, count): the plain data in order. Throws Damaged when a hash doesn't match;
// what was handed to sink before is then thrown away by the caller (the whole install fails).
template <typename Sink>
void StreamContent(ContentSource& src, const Content& c, const uint8_t titleKey[16], Sink&& sink)
{
    const Aes128 aes(titleKey);
    const std::string name = "content " + Hex8(c.id);
    if (c.size)   // it is all there, before hours are spent on it
    {
        uint8_t last;
        src.ReadRaw(c, c.size - 1, &last, 1);
    }
    if (!c.Hashed())
    {
        // one CBC stream, IV = the content index (big-endian) and zeros. The TMD's SHA-1 is of the plain content of
        // its stated size (taken also over the whole last 16-byte block, which some titles' hashes cover)
        const uint64_t raw = Add(c.size, 15, name.c_str()) / 16 * 16;
        uint8_t iv[16] = { (uint8_t)(c.index >> 8), (uint8_t)c.index };
        Sha1 exact, padded;
        std::vector<uint8_t> buf(1 << 20);
        for (uint64_t at = 0; at < raw; at += buf.size())
        {
            const size_t n = (size_t)std::min<uint64_t>(buf.size(), raw - at);
            src.ReadRaw(c, at, buf.data(), n);
            aes.CbcDecrypt(iv, buf.data(), buf.data(), n);
            const size_t data = (size_t)std::min<uint64_t>(n, c.size > at ? c.size - at : 0);
            exact.Update(buf.data(), data);
            padded.Update(buf.data(), n);
            if (data) sink(at, buf.data(), data);
        }
        uint8_t a[20], b[20];
        exact.Final(a);
        padded.Final(b);
        std::fill(buf.begin(), buf.end(), (uint8_t)0);
        if (std::memcmp(a, c.hash, 20) != 0 && std::memcmp(b, c.hash, 20) != 0) NoMatch(c, name + " doesn't match the title's TMD");
        return;
    }
    // hashed: blocks of 0x10000 = 0x400 bytes of hashes (H0, H1, H2: 16 SHA-1 each, IV zero) + 0xFC00 of data (IV = the
    // first 16 bytes of the block's own H0). H0 = SHA-1 of a block's data, H1 of a group of 16 H0, H2 of 16 H1, and the
    // H3 list (beside the content) of 16 H2; the TMD holds the SHA-1 of the H3 list.
    if (c.size == 0 || c.size % kChunk) Damaged(name + "'s size");
    const uint64_t blocks = c.size / kChunk;
    const std::vector<uint8_t> h3 = src.H3(c);
    uint8_t digest[20];
    Sha1::Of(h3.data(), h3.size(), digest);
    // (at least an entry for every 4096 blocks; one more was seen written: its hash in the TMD proves the list either way)
    if (h3.size() < (blocks + 4095) / 4096 * 20 || std::memcmp(digest, c.hash, 20) != 0) NoMatch(c, name + "'s H3 list doesn't match the title's TMD");
    std::vector<uint8_t> buf(16 * kChunk);
    for (uint64_t first = 0; first < blocks; first += 16)
    {
        const size_t count = (size_t)std::min<uint64_t>(16, blocks - first);
        src.ReadRaw(c, first * kChunk, buf.data(), count * kChunk);
        for (size_t k = 0; k < count; k++)
        {
            const uint64_t b = first + k;
            uint8_t* blk = buf.data() + k * kChunk;
            uint8_t iv[16] = {};
            aes.CbcDecrypt(iv, blk, blk, 0x400);
            const uint8_t* h0 = blk;
            const uint8_t* h1 = blk + 0x140;
            const uint8_t* h2 = blk + 0x280;
            std::memcpy(iv, h0 + (b % 16) * 20, 16);
            aes.CbcDecrypt(iv, blk + 0x400, blk + 0x400, kHashed);
            Sha1::Of(blk + 0x400, kHashed, digest);
            bool ok = std::memcmp(digest, h0 + (b % 16) * 20, 20) == 0;
            Sha1::Of(h0, 0x140, digest);
            ok = ok && std::memcmp(digest, h1 + (b / 16 % 16) * 20, 20) == 0;
            Sha1::Of(h1, 0x140, digest);
            ok = ok && std::memcmp(digest, h2 + (b / 256 % 16) * 20, 20) == 0;
            Sha1::Of(h2, 0x140, digest);
            ok = ok && std::memcmp(digest, h3.data() + (b / 4096) * 20, 20) == 0;
            if (!ok) Damaged(name + ", block " + std::to_string(b) + ", doesn't match its hashes");
            sink(b * kHashed, blk + 0x400, kHashed);
        }
    }
    std::fill(buf.begin(), buf.end(), (uint8_t)0);
}

// The data size a content holds (what files may use)
uint64_t DataSize(const Content& c) { return c.Hashed() ? c.size / kChunk * kHashed : c.size; }

// Whether the title key opens content 0: its first plain bytes are the file table's "FST". Cheap, so a wrong common key
// is told apart from a damaged title before anything is written.
bool OpensFileTable(ContentSource& src, const Content& c, const uint8_t titleKey[16])
{
    const Aes128 aes(titleKey);
    uint8_t blk[0x410];
    if (!c.Hashed())
    {
        if (c.size < 16) return false;
        uint8_t iv[16] = { (uint8_t)(c.index >> 8), (uint8_t)c.index };
        src.ReadRaw(c, 0, blk, 16);
        aes.CbcDecrypt(iv, blk, blk, 16);
    }
    else
    {
        if (c.size < kChunk) return false;
        uint8_t iv[16] = {};
        src.ReadRaw(c, 0, blk, 0x410);
        aes.CbcDecrypt(iv, blk, blk, 0x400);
        std::memcpy(iv, blk, 16);   // block 0's H0
        aes.CbcDecrypt(iv, blk + 0x400, blk + 0x400, 16);
        std::memmove(blk, blk + 0x400, 16);
    }
    const bool ok = (Be32(blk) & 0xFFFFFF00) == 0x46535400;
    Wipe(blk, sizeof blk);
    return ok;
}

fs::path PathOf(const fs::path& root, const std::string& rel)
{
    // (names were checked: UTF-8, no separators); one folder per part
    fs::path p = root;
    size_t at = 0;
    while (at <= rel.size())
    {
        const size_t slash = std::min(rel.find('/', at), rel.size());
        const std::string part = rel.substr(at, slash - at);
        p /= FromU8(part);
        at = slash + 1;
    }
    return p;
}

// Opens a file of the game that must not be there yet. Two names can be one file for the system: Windows treats upper
// and lower case of every alphabet as the same, and SafeName's callers compare A to Z only.
void CreateNew(std::ofstream& out, const fs::path& p, const std::string& name)
{
    std::error_code ec;
    if (fs::exists(fs::symlink_status(p, ec))) Damaged(name + " is there twice under names this system takes for one");
    out.open(p, std::ios::binary | std::ios::trunc);
    if (!out) Throw(WiiuOpen::Refused, "The installed game's files couldn't be written.");
}

// Writes one content's files from its plain data, in order (files sorted by offset, none overlapping)
class ContentWriter
{
public:
    ContentWriter(const fs::path& root, std::vector<const FstFile*> files, const WiiuLimits& limits) : m_root(root), m_files(std::move(files)), m_limits(limits) {}
    void operator()(uint64_t at, const uint8_t* p, size_t n)
    {
        if (m_limits.cancel && *m_limits.cancel) Throw(WiiuOpen::Refused, "The install was cancelled.");
        while (m_next < m_files.size())
        {
            const FstFile& f = *m_files[m_next];
            const uint64_t start = f.offset + m_written, end = f.offset + f.size;
            if (start >= at + n) return;              // starts later
            if (start < at) Damaged(f.path + " isn't in its content's data");   // (can't happen with sorted, checked files)
            if (!m_out.is_open()) CreateNew(m_out, PathOf(m_root, f.path), f.path);
            const size_t take = (size_t)(std::min<uint64_t>(end, at + n) - start);
            if (!m_out.write((const char*)p + (start - at), (std::streamsize)take)) Throw(WiiuOpen::Refused, "The installed game's files couldn't be written (is the disk full?).");
            m_written += take;
            if (m_limits.done) *m_limits.done += take;
            if (m_written == f.size)
            {
                m_out.close();
                if (!m_out) Throw(WiiuOpen::Refused, "The installed game's files couldn't be written (is the disk full?).");
                m_next++;
                m_written = 0;
            }
            else return;
        }
    }
    bool Done() const { return m_next == m_files.size(); }

private:
    fs::path m_root;
    std::vector<const FstFile*> m_files;
    size_t m_next = 0;
    uint64_t m_written = 0;
    const WiiuLimits& m_limits;
    std::ofstream m_out;
};

// The test program's look at an install under way (wiiu_test::g_step); nothing in the program
void TestStep([[maybe_unused]] const char* step, [[maybe_unused]] const fs::path& part)
{
#ifdef RECOMP_WIIU_KEY_TEST
    if (wiiu_test::g_step) wiiu_test::g_step(step, part);
#endif
}

bool Wanted(const std::string& path)
{
    const std::string top = Lower(path.substr(0, path.find('/')));
    return top == "code" || top == "content" || top == "meta";
}

// How far a title got: of two readings of a disc that both fail, the one that got further says what is wrong
enum class Progress { None, KeyDoesntOpen, Opened };

// A title whose ticket, TMD and file table are read and checked
struct OpenTitle
{
    uint8_t key[16] = {};
    Tmd tmd;
    Fst fst;
    OpenTitle() = default;
    OpenTitle(const OpenTitle&) = delete;
    OpenTitle& operator=(const OpenTitle&) = delete;
    ~OpenTitle() { Wipe(key, sizeof key); }
};
void Open(OpenTitle& t, const std::vector<uint8_t>& tik, const std::vector<uint8_t>& tmdBytes, ContentSource& src,
          const uint8_t common[16], const WiiuLimits& lim, Progress& progress)
{
    uint64_t ticketTitle = 0;
    TitleKey(tik, common, t.key, ticketTitle);
    t.tmd = ParseTmd(tmdBytes, lim);
    if (t.tmd.titleId != ticketTitle) Throw(WiiuOpen::Refused, "This Wii U title's ticket belongs to another title.");
    const Content& c0 = *t.tmd.Index(0);
    if (DataSize(c0) > lim.fst) Throw(WiiuOpen::TooBig, "This Wii U game's file table is too big.");
    progress = Progress::KeyDoesntOpen;
    if (!OpensFileTable(src, c0, t.key))
        Throw(WiiuOpen::AskKeyFile, "The values in your Wii U key file don't open this game.");
    progress = Progress::Opened;
    std::vector<uint8_t> table;   // (the key opens it, and StreamContent sees first that it is all there)
    StreamContent(src, c0, t.key, [&](uint64_t, const uint8_t* p, size_t n) {
        if (table.capacity() == 0) table.reserve((size_t)DataSize(c0));
        table.insert(table.end(), p, p + n);
    });
    t.fst = ParseFst(table, lim, "the title");
    src.SetSections(t.fst.sectionAddress);
}

// An opened title into part: code/, content/, meta/
void InstallTitle(const OpenTitle& t, ContentSource& src, const fs::path& part, const WiiuLimits& lim, WiiuOpenResult& r)
{
    const Tmd& tmd = t.tmd;
    const Fst& fst = t.fst;
    // what is written: code/, content/, meta/ only; sizes and places checked before the first byte is written
    std::map<uint16_t, std::vector<const FstFile*>> byContent;
    uint64_t total = 0;
    uint32_t count = 0;
    for (const FstFile& f : fst.files)
    {
        if (!Wanted(f.path)) continue;
        const Content* c = tmd.Index(f.section);
        if (!c) Damaged(f.path + " lies in a content the TMD doesn't list");
        if (Add(f.offset, f.size, "a file's place") > DataSize(*c)) Damaged(f.path + " is bigger than its content");
        if (f.size > lim.file) Throw(WiiuOpen::TooBig, "A file of this Wii U game is bigger than the install allows.");
        total = Add(total, f.size, "the files' sizes");
        if (total > lim.total || ++count > lim.files) Throw(WiiuOpen::TooBig, "This Wii U game is bigger than the install allows.");
        byContent[f.section].push_back(&f);
    }
    if (count == 0) Damaged("the title holds no code, content or meta files");
    // and what is read for it: a content can state far more than its files need (hashes and other data come on top)
    uint64_t read = 0;
    for (auto& [index, files] : byContent) read = Add(read, tmd.Index(index)->size, "the contents' sizes");
    if (read > Add(lim.total, lim.total / 32 + (16u << 20), "the limit")) Throw(WiiuOpen::TooBig, "This Wii U game is bigger than the install allows.");
    if (lim.checkSpace)
    {
        std::error_code ec;
        const fs::space_info s = fs::space(part, ec);
        if (!ec && (s.available < lim.spareSpace || s.available - lim.spareSpace < total)) Throw(WiiuOpen::TooBig, "There isn't enough free space for this Wii U game.");
    }
    if (lim.expected) *lim.expected = total;
    if (lim.done) *lim.done = 0;
    TestStep("write", part);
    for (const std::string& d : fst.dirs)
        if (Wanted(d)) fs::create_directories(PathOf(part, d));
    for (auto& [index, files] : byContent)
    {
        std::sort(files.begin(), files.end(), [](const FstFile* a, const FstFile* b) { return a->offset < b->offset; });
        std::vector<const FstFile*> data;
        for (size_t i = 0; i < files.size(); i++)
        {
            if (i + 1 < files.size() && files[i]->offset + files[i]->size > files[i + 1]->offset) Damaged(files[i]->path + " overlaps another file");
            fs::create_directories(PathOf(part, files[i]->path).parent_path());
            if (files[i]->size == 0)
            {
                std::ofstream empty;
                CreateNew(empty, PathOf(part, files[i]->path), files[i]->path);
            }
            else data.push_back(files[i]);
        }
        if (data.empty()) continue;
        ContentWriter w(part, data, lim);
        StreamContent(src, *tmd.Index(index), t.key, w);
        if (!w.Done()) Damaged("a file lies past its content's end");
    }
    r.bytes = total;
    r.files = count;
}

// ---- a disc image ----
struct Partition
{
    std::string name;
    uint64_t volume = 0;   // the first volume's place in bytes
};
Volume ReadVolume(Image& img, uint64_t at, const WiiuLimits& lim)
{
    uint8_t h[64];
    img.Read(at, h, sizeof h);
    if (Be32(h) != kVolumeMagic) Damaged("a partition's volume header");
    Volume v;
    v.blockSize = Be32(h + 4);
    const uint32_t h3Size = Be32(h + 12), h3Count = Be32(h + 16);
    v.fstSize = Be32(h + 20);
    if (v.blockSize < 0x200 || v.blockSize > 0x100000 || (v.blockSize & (v.blockSize - 1))) Damaged("a volume's block size");
    v.fstAt = Mul(Be32(h + 24), v.blockSize, "a volume's file table");
    if (v.fstSize < 0x20 || v.fstSize > lim.fst) Damaged("a volume's file table size");
    if (h3Size > (16u << 20) || h3Count > lim.contents + 1 || (uint64_t)h3Count * 4 > h3Size) Damaged("a volume's H3 lists");
    if (h3Size)
    {
        const uint64_t from = Add(at, 64, "a volume's H3 lists");
        img.Require(from, h3Size);
        v.lists.resize(h3Size);
        img.Read(from, v.lists.data(), h3Size);
    }
    for (uint32_t i = 0; i < h3Count; i++)
    {
        const uint8_t* place = v.lists.data() + 4 * i;
        Volume::List l{ Be32(place), i + 1 < h3Count ? Be32(place + 4) : h3Size, {} };
        // (an entry that names no list keeps its number, empty; the order keeps this to one pass over the lists)
        if (l.from > l.to || l.to > h3Size || (i && l.from < v.h3[i - 1].to)) l.from = l.to = i ? v.h3[i - 1].to : 0;
        Sha1::Of(v.lists.data() + l.from, l.to - l.from, l.hash.data());
        v.h3.push_back(l);
    }
    return v;
}

// The first of a few elements of a meta.xml that holds text: one line of UTF-8 for a list, or empty
std::string MetaName(const std::vector<uint8_t>& xml)
{
    const std::string s(xml.begin(), xml.end());
    for (const char* tag : { "<longname_en", "<shortname_en", "<longname_ja" })
    {
        const size_t at = s.find(tag);
        const size_t from = at == std::string::npos ? at : s.find('>', at);
        const size_t to = from == std::string::npos ? from : s.find('<', from);
        if (to == std::string::npos) continue;
        std::string n = s.substr(from + 1, std::min<size_t>(to - from - 1, 400));
        static const char* const kEntities[][2] = { { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&apos;", "'" }, { "&amp;", "&" } };
        for (auto& e : kEntities)
            for (size_t p = 0; (p = n.find(e[0], p)) != std::string::npos; p++) n.replace(p, std::strlen(e[0]), e[1]);
        for (char& c : n)
            if ((unsigned char)c < 0x20 || c == 0x7F) c = ' ';
        for (size_t p = 0; p + 1 < n.size(); p++)   // U+0080 to U+009F are control signs too, and some terminals obey them
            if ((unsigned char)n[p] == 0xC2 && (unsigned char)n[p + 1] >= 0x80 && (unsigned char)n[p + 1] < 0xA0) n.replace(p, 2, " ");
        while (!n.empty() && n.back() == ' ') n.pop_back();
        while (!n.empty() && n.front() == ' ') n.erase(0, 1);
        // (only text that is whole UTF-8: SafeName's check on it, with the signs a file name can't have left out)
        std::string check = "x";
        for (char c : n)
            if ((unsigned char)c >= 0x80) check += c;
        if (!n.empty() && check.size() < 255 && SafeName(check)) return n;
    }
    return {};
}

// An opened title's name from its meta/meta.xml; empty if that isn't quickly read
std::string TitleName(const OpenTitle& t, ContentSource& src)
{
    for (const FstFile& f : t.fst.files)
    {
        if (Lower(f.path) != "meta/meta.xml") continue;
        const Content* c = t.tmd.Index(f.section);
        if (!c || f.size > (256u << 10) || c->size > (16u << 20)) return {};
        std::vector<uint8_t> xml;
        StreamContent(src, *c, t.key, [&](uint64_t at, const uint8_t* p, size_t n) {
            const uint64_t from = std::max(at, f.offset), to = std::min(at + n, f.offset + f.size);
            if (from < to) xml.insert(xml.end(), p + (from - at), p + (to - at));
        });
        return MetaName(xml);
    }
    return {};
}

const char* kPartMarker = ".recomparch-wiiu-install";   // marks a "<out>.part" folder as ours, so only ours is removed

// Removes our "<out>.part": the mark last, so that a folder that can't be emptied now is still ours at the next try
void RemovePart(const fs::path& part)
{
    std::error_code ec;
    if (!fs::exists(part / kPartMarker, ec)) return;
    bool empty = true;
    for (fs::directory_iterator it(part, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename() != kPartMarker)
        {
            std::error_code failed;
            fs::remove_all(it->path(), failed);
            if (failed) empty = false;
        }
    if (empty && !ec) fs::remove_all(part, ec);
}
void MakePart(const fs::path& part)
{
    std::error_code ec;
    RemovePart(part);
    if (fs::exists(fs::symlink_status(part, ec)) && !fs::exists(part / kPartMarker, ec))
        Throw(WiiuOpen::Refused, "The folder to install this game into is already there.");
    fs::create_directories(part);
    std::ofstream(part / kPartMarker).put('\n');
}

void InstallDisc(Image& img, const uint8_t discKey[16], const uint8_t common[16], const fs::path& part,
                 const WiiuLimits& lim, uint64_t titleId, WiiuOpenResult& r)
{
    const Aes128 aes(discKey);
    // the table of contents: 0x800 bytes of header (block size, partition count), then 128 bytes per partition
    const std::vector<uint8_t> toc =
        DiscReadTable(img, aes, kContentsAt, 0x8000, DiscKeyOpens(img, discKey, Reading::Chunks) ? Reading::Chunks : Reading::Chained);
    if (Be32(toc.data()) != kContentsMagic) Damaged("the disc's table of contents");
    const uint64_t discBlock = Be32(toc.data() + 4);
    const uint32_t count = Be32(toc.data() + 0x1C);
    if (discBlock < 0x200 || discBlock > 0x100000 || (discBlock & (discBlock - 1)) || count == 0 || count > 240) Damaged("the disc's table of contents");
    std::vector<Partition> parts;
    for (uint32_t i = 0; i < count; i++)
    {
        const uint8_t* e = toc.data() + 0x800 + i * 128;
        Partition p;
        p.name.assign((const char*)e, strnlen((const char*)e, 31));
        if (e[31] == 0 || e[31] > 8) Damaged("the disc's partition table");
        p.volume = Mul(Be32(e + 32), discBlock, "a partition's place");
        parts.push_back(p);
    }
    auto find = [&](const std::string& prefix) -> const Partition* {
        for (const Partition& p : parts)
            if (p.name.compare(0, prefix.size(), prefix) == 0) return &p;
        return nullptr;
    };
    const Partition* si = find("SI");
    if (!si) Damaged("the disc has no SI partition");
    WiiuLimits siLim = lim;   // (it holds a few small files per title)
    siLim.fst = std::min<uint32_t>(lim.fst, 1u << 20);
    siLim.files = std::min<uint32_t>(lim.files, 2048);
    const Volume siVol = ReadVolume(img, si->volume, siLim);
    const uint64_t siAt = Add(si->volume, siVol.fstAt, "the SI table");
    std::vector<uint8_t> siTable = DiscReadTable(img, aes, siAt, (size_t)siVol.fstSize, Reading::Chunks);
    if ((Be32(siTable.data()) & 0xFFFFFF00) != 0x46535400) siTable = DiscReadTable(img, aes, siAt, (size_t)siVol.fstSize, Reading::Chained);
    const Fst siFst = ParseFst(siTable, siLim, "the disc's SI partition");
    // a file's first bytes (at most max) in both readings; one entry if they agree from byte `from` on. What lies before
    // it is the signature, which nothing here reads: a difference there alone would only install a damaged game twice.
    constexpr size_t kTicketFrom = 0x1BF, kTmdFrom = 0x18C;   // (the title key; the title ID)
    auto readSi = [&](const std::string& path, size_t max, bool whole, size_t from) {
        std::vector<std::vector<uint8_t>> found;
        for (const FstFile& f : siFst.files)
            if (Lower(f.path) == Lower(path))
            {
                if (whole && f.size > max) Damaged(path + " on the disc");
                const uint64_t cluster = Add(si->volume, Mul(siFst.sectionAddress[f.section], siVol.blockSize, "the SI partition"), "the SI partition");
                const size_t size = std::min<size_t>(f.size, max);
                found.push_back(DiscReadFile(img, aes, cluster, f.section, f.offset, size, Reading::Chunks));
                found.push_back(DiscReadFile(img, aes, cluster, f.section, f.offset, size, Reading::Chained));
                if (size > from && std::equal(found[0].begin() + (ptrdiff_t)from, found[0].end(), found[1].begin() + (ptrdiff_t)from)) found.pop_back();
                break;
            }
        return found;
    };
    // each folder of the SI partition belongs to one title: its ticket names the game partition "GM<title ID>". Only
    // the ticket's start is read here, and only games are kept (title ID 00050000..., a demo's 00050002...): an update,
    // add-on or system title on the disc is never installed as the game.
    constexpr size_t kTicket = 0x1DC + 8;   // (all that is needed of one)
    struct Found
    {
        std::string folder;
        const Partition* gm;
        uint64_t id;
    };
    std::vector<Found> games;
    size_t folders = 0;
    for (const std::string& d : siFst.dirs)
    {
        if (d.find('/') != std::string::npos) continue;
        if (++folders > 240) Damaged("the disc lists more titles than it can hold");
        for (const std::vector<uint8_t>& tik : readSi(d + "/title.tik", kTicket, false, kTicketFrom))
        {
            if (tik.size() < kTicket) break;
            const uint64_t id = Be64(tik.data() + 0x1DC);
            const uint32_t kind = (uint32_t)(id >> 32);
            char name[24];
            std::snprintf(name, sizeof name, "GM%016llX", (unsigned long long)id);
            const Partition* gm = find(name);
            if (!gm || (kind != 0x00050000 && kind != 0x00050002)) continue;
            if (std::none_of(games.begin(), games.end(), [&](const Found& g) { return g.id == id; })) games.push_back({ d, gm, id });
            break;
        }
    }
    if (games.empty()) Throw(WiiuOpen::Refused, "This Wii U disc image holds no game, only updates or other data.");

    // Opens a game and hands it to use, with each reading of its ticket and TMD until one goes through. If none does,
    // what the reading that got furthest said is the answer.
    auto withGame = [&](const Found& g, const WiiuLimits& limits, auto&& use) {
        const Volume vol = ReadVolume(img, g.gm->volume, limits);
        const auto tiks = readSi(g.folder + "/title.tik", kTicket, false, kTicketFrom), tmds = readSi(g.folder + "/title.tmd", 1 << 20, true, kTmdFrom);
        if (tmds.empty()) Damaged(g.folder + "/title.tmd isn't on the disc");
        bool failed = false;
        Fail best{ WiiuOpen::Damaged, "" };
        Progress furthest = Progress::None;
        for (const auto& tik : tiks)
            for (const auto& tmd : tmds)
            {
                Progress progress = Progress::None;
                try
                {
                    GmSource src(img, g.gm->volume, vol);
                    OpenTitle t;
                    Open(t, tik, tmd, src, common, limits, progress);
                    if (t.tmd.titleId != g.id) Damaged("a title's ticket on the disc");
                    use(t, src);
                    return;
                }
                catch (const Fail& f)
                {
                    if (!failed || progress > furthest) best = f, furthest = progress;
                    failed = true;
                    if (progress == Progress::Opened && f.what != WiiuOpen::Damaged) throw;   // (a full disk, a limit: not the reading)
                }
            }
        throw best;
    };
    const Found* game = games.size() == 1 && titleId == 0 ? &games[0] : nullptr;
    for (const Found& g : games)
        if (titleId && g.id == titleId) game = &g;
    if (!game)
    {
        // several, and none chosen (or one that isn't there): their names, and nothing installed
        size_t opened = 0, tried = 0;
        for (const Found& g : games)
        {
            WiiuDiscTitle title{ g.id, {} };
            if (tried < 16)
            {
                tried++;
                try
                {
                    WiiuLimits named = lim;
                    named.fst = std::min<uint32_t>(lim.fst, 4u << 20);
                    withGame(g, named, [&](const OpenTitle& t, ContentSource& src) { opened++; title.name = TitleName(t, src); });
                }
                catch (const Fail& f)
                {
                    if (f.what != WiiuOpen::AskKeyFile) opened++;   // (it gets no name; choosing it says what is wrong)
                }
            }
            r.titles.push_back(title);
        }
        if (!opened) Throw(WiiuOpen::AskKeyFile, "The values in your Wii U key file don't open this game.");
        Throw(WiiuOpen::AskTitle, titleId ? "The chosen game isn't on this disc image. Choose one of its games."
                                          : "This disc image holds more than one game. Choose one.");
    }
    bool wrote = false;
    withGame(*game, lim, [&](const OpenTitle& t, ContentSource& src) {
        if (wrote) MakePart(part);   // (what the other reading left)
        wrote = true;
        InstallTitle(t, src, part, lim, r);
    });
}

// The disc key that lies beside the image, in <name>.key, game.key, disc.key or keys.txt: the one that opens it. The
// lists read are wiped here.
bool FindDiscKey(const fs::path& image, Image& img, uint8_t key[16])
{
    struct List
    {
        std::vector<std::array<uint8_t, 16>> keys;
        ~List() { for (auto& k : keys) Wipe(k.data(), 16); }
    } list;
    std::string stem = U8(image.stem());
    const std::string low = Lower(stem);
    if (low.size() > 6 && low.compare(low.size() - 6, 6, "_part1") == 0) stem.resize(stem.size() - 6);
    for (const std::string& n : { stem + ".key", std::string("game.key"), std::string("disc.key"), std::string("keys.txt") })
    {
        const fs::path f = FindNamed(image.parent_path(), n);
        if (f.empty() || !WiiuPlain_ReadDiscKeys(f, list.keys)) continue;
        for (const auto& k : list.keys)
            if (DiscKeyOpens(img, k.data()))
            {
                std::memcpy(key, k.data(), 16);
                return true;
            }
    }
    return false;
}
}   // namespace

#endif   // RECOMP_PLAYER_KEYS

WiiuOpenResult WiiuPlain_Install(const fs::path& picked, const fs::path& outFolder, const NamedKeys* keys, const uint8_t* discKey,
                                 const WiiuLimits& limits, uint64_t titleId)
{
    WiiuOpenResult r;
    const WiiuSource kind = WiiuPlain_Detect(picked);
    if (kind == WiiuSource::Plain)
    {
        r.what = WiiuOpen::Plain;
        r.folder = picked;
        return r;
    }
    if (kind == WiiuSource::Unknown)
    {
        r.message = "That isn't a Wii U game this program can install (a decrypted game's folder, a title's folder with "
                    "title.tmd, or a .wud or .wux disc image).";
        return r;
    }
#if !RECOMP_PLAYER_KEYS
    (void)outFolder, (void)keys, (void)discKey, (void)limits, (void)titleId;
    r.what = WiiuOpen::NotSupported;
    r.message = "This Wii U game is encrypted, which this version of the program doesn't read.";
    return r;
#else
    std::error_code ec;
    // ("game/" is "game": else "<out>.part" would lie inside the folder it is to become)
    fs::path out = outFolder.lexically_normal();
    if (!out.has_filename()) out = out.parent_path();
    if (!out.has_filename() || fs::exists(fs::symlink_status(out, ec)))
    {
        r.message = "The folder to install this game into is already there.";
        return r;
    }
    if (!keys)
    {
        r.what = WiiuOpen::AskKeyFile;
        r.message = "This Wii U game is encrypted: the Wii U key file is needed.";
        return r;
    }
    auto value = keys->find("wiiu_common");
    if (value == keys->end() || value->second.size() != 16)
    {
        r.what = WiiuOpen::AskKeyFile;
        r.missing = { "wiiu_common" };
        r.message = "This game needs values that aren't in your key file: wiiu_common.";
        return r;
    }
    const uint8_t* common = value->second.data();
    fs::path part = out;
    part += ".part";
    try
    {
        std::unique_ptr<Image> img;
        uint8_t disc[16] = {};
        struct WipeDisc
        {
            uint8_t* k;
            ~WipeDisc() { Wipe(k, 16); }
        } wipeDisc{ disc };
        if (kind == WiiuSource::Wud || kind == WiiuSource::Wux)
        {
            if (kind == WiiuSource::Wux) img = std::make_unique<WuxImage>(picked, limits.image);
            else img = std::make_unique<RawImage>(picked, limits.image);
            if (img->Size() < 0x20000) Damaged("the disc image is too short");
            bool found = false;
            if (discKey)
            {
                found = DiscKeyOpens(*img, discKey);
                if (found) std::memcpy(disc, discKey, 16);
                else Throw(WiiuOpen::AskDiscKey, "That disc key doesn't open this disc image.");
            }
            else found = FindDiscKey(picked, *img, disc);
            if (!found)
                Throw(WiiuOpen::AskDiscKey, "This Wii U disc image needs its own disc key: choose its key file (16 bytes, or "
                                            "32 hex digits). It is used once, to install the game, and isn't kept.");
        }
        // our own scratch: "<out>.part", marked; an older one of ours is removed first, anything else is left alone
        MakePart(part);
        if (img) InstallDisc(*img, disc, common, part, limits, titleId, r);
        else
        {
            fs::path tmd = FindNamed(picked, "title.tmd"), tik = FindNamed(picked, "title.tik");
            if (tmd.empty()) tmd = FindNamed(picked, "tmd");
            if (tik.empty()) tik = FindNamed(picked, "cetk");
            if (tik.empty()) Throw(WiiuOpen::PartMissing, "A part of this Wii U game is missing: title.tik.");
            std::vector<uint8_t> tmdBytes, tikBytes;
            if (!ReadSmall(tmd, 1 << 20, tmdBytes)) Damaged("the title's TMD");
            if (!ReadSmall(tik, 1 << 20, tikBytes)) Damaged("the title's ticket");
            NusSource src(picked);
            OpenTitle t;
            Progress progress = Progress::None;
            Open(t, tikBytes, tmdBytes, src, common, limits, progress);
            InstallTitle(t, src, part, limits, r);
        }
        TestStep("rename", part);
        // the mark goes last: a rename that fails leaves a folder that is still known as ours. On Windows a virus
        // scanner can hold a new folder for a moment, so it is tried for two seconds.
        for (int i = 0;; i++)
        {
            fs::rename(part, out, ec);
            if (!ec) break;
            if (i == 9) Throw(WiiuOpen::Refused, "The installed game's folder couldn't be given its name.");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        fs::remove(out / kPartMarker, ec);
        r.what = WiiuOpen::Plain;
        r.folder = out;
        r.message.clear();
    }
    catch (const Fail& f)
    {
        RemovePart(part);
        r.bytes = 0;
        r.files = 0;
        r.what = f.what;
        r.message = f.message;
    }
    catch (const std::bad_alloc&)
    {
        RemovePart(part);
        r = {};
        r.what = WiiuOpen::TooBig;
        r.message = "There isn't enough memory to install this Wii U game.";
    }
    catch (const std::exception&)   // (filesystem errors: a folder or file that can't be made)
    {
        RemovePart(part);
        r = {};
        r.what = WiiuOpen::Refused;
        r.message = "The installed game's files couldn't be written.";
    }
    return r;
#endif
}

#if RECOMP_PLAYER_KEYS && defined(RECOMP_WIIU_KEY_TEST)
namespace wiiu_test
{
void CbcEncrypt(const uint8_t key[16], uint8_t iv[16], uint8_t* data, size_t size) { Aes128(key).CbcEncrypt(iv, data, data, size); }
void (*g_step)(const char* step, const fs::path& part) = nullptr;
void Sha1(const void* data, size_t size, uint8_t out[20]) { wiiu_crypto::Sha1::Of(data, size, out); }
}
#endif
