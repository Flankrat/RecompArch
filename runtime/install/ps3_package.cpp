// SPDX-License-Identifier: GPL-3.0-or-later
// PlayStation 3 packages (ps3_package.h).
#include "ps3_package.h"
#include "file_names.h"
#include "player_key.h"
#include "ps3_aes.h"
#include "../platform/sha1.h"
#include "../platform/utf8_text.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace
{
constexpr uint32_t kMostFiles = 100000;
constexpr uint32_t kRow = 0x20;   // one entry of the list

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint64_t Be64(const uint8_t* p) { return uint64_t(Be32(p)) << 32 | Be32(p + 4); }
bool Within(uint64_t at, uint64_t size, uint64_t whole) { return at <= whole && size <= whole - at; }
}   // namespace

bool Ps3Package::Is(const std::vector<uint8_t>& b)
{
    // 7F "PKG", then finalized (80 00) or not (00 00), then the kind: 1 PlayStation 3 (2: PSP and Vita)
    return b.size() >= 0x80 && !std::memcmp(b.data(), "\x7FPKG", 4) && (b[4] == 0x80 || b[4] == 0) && b[5] == 0 && b[6] == 0 && b[7] == 1;
}
bool Ps3Package::NeedsKey(const std::vector<uint8_t>& b) { return b.size() > 4 && b[4] == 0x80; }

Ps3Package::~Ps3Package() { PlayerKey_Wipe(m_key, sizeof(m_key)); }

bool Ps3Package::Turn(const uint8_t* key, const uint8_t start[16], uint64_t at, uint8_t* data, size_t size)
{
    if (key)
    {
#if RECOMP_PLAYER_KEYS
        // the counter for this place: `start` plus the number of 16-byte blocks before it, as one big-endian number
        uint8_t counter[16];
        std::memcpy(counter, start, 16);
        uint64_t add = at / 16;
        for (int i = 15; i >= 0 && add; i--)
        {
            add += counter[i];
            counter[i] = (uint8_t)add;
            add >>= 8;
        }
        ps3aes::Ctr(key, counter, data, size);
        return true;
#else
        (void)at, (void)data, (void)size, (void)start;
        return false;
#endif
    }
    // a homebrew package: each 16 bytes against the start of the SHA-1 of 64 bytes made from the header and the block's number
    uint8_t block[64] = {}, hash[20];
    std::memcpy(block, start, 8), std::memcpy(block + 8, start, 8);
    std::memcpy(block + 16, start + 8, 8), std::memcpy(block + 24, start + 8, 8);
    for (size_t i = 0; i < size; i += 16)
    {
        const uint64_t n = (at + i) / 16;
        for (int k = 0; k < 8; k++) block[56 + k] = (uint8_t)(n >> (56 - 8 * k));
        if (!Sha1_Hash(block, sizeof(block), hash)) return false;
        for (size_t k = 0; k < 16 && i + k < size; k++) data[i + k] ^= hash[k];
    }
    return true;
}

bool Ps3Package::ReadAt(uint64_t at, uint8_t* data, size_t size)
{
    // (from the start of a block of 16 on; a name can begin anywhere)
    const size_t before = (size_t)(at % 16);
    if (!Within(at, size, m_size)) return false;
    std::vector<uint8_t> piece(before + size);
    m_in.clear();
    if (!m_in.seekg((std::streamoff)(m_data + at - before)) || !m_in.read((char*)piece.data(), (std::streamsize)piece.size())) return false;
    if (!Turn(m_locked ? m_key : nullptr, m_start, at - before, piece.data(), piece.size())) return false;
    std::copy(piece.begin() + (ptrdiff_t)before, piece.end(), data);
    return true;
}

// Reads the list of files. false: it makes no sense, so these aren't the right bytes to begin from (or the package is damaged)
bool Ps3Package::List(uint32_t count)
{
    m_files.clear();
    std::vector<uint8_t> rows((size_t)count * kRow);
    if (!ReadAt(0, rows.data(), rows.size())) return false;
    std::set<std::string> names;   // (upper and lower case count as one, as they do for Windows)
    uint64_t text = 0, all = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        const uint8_t* r = &rows[(size_t)i * kRow];
        const uint32_t name = Be32(r), length = Be32(r + 4), flags = Be32(r + 0x18);
        Ps3PackageFile f;
        f.at = Be64(r + 8), f.size = Be64(r + 0x10), f.kind = flags & 0xFF;
        if (!length || length > 1024 || (text += length) > (32u << 20) || !Within(name, length, m_size) || !Within(f.at, f.size, m_size)) return false;
        // (several entries may name the same bytes: together they can't be more than the package has)
        if ((all += f.size) > m_size) return false;
        f.path.resize(length);
        if (!ReadAt(name, (uint8_t*)f.path.data(), length)) return false;
        while (!f.path.empty() && f.path.back() == '\0') f.path.pop_back();
        if (!f.path.empty() && f.path.back() == '/') f.path.pop_back();
        // every part of the path has to be an ordinary name: a wrong value gives noise here
        if (!Utf8_IsValid(f.path)) return false;
        for (size_t from = 0; from <= f.path.size();)
        {
            const size_t to = std::min(f.path.find('/', from), f.path.size());
            if (!FileName_IsPlain(f.path.substr(from, to - from))) return false;
            from = to + 1;
        }
        std::string low = f.path;
        for (char& c : low)
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        const bool folder = f.kind == 4 || f.kind == 0x12, again = !names.insert(low).second;
        if (folder) continue;
        // (a file there twice; one encrypted with the PSP's value, which no PlayStation 3 game has; one not at a block's start)
        if (again || (flags >> 28 & 7) != 0 || (f.size && f.at % 16)) return false;
        m_files.push_back(std::move(f));
    }
    return !m_files.empty();
}

Ps3PackageOpen Ps3Package::Open(const std::filesystem::path& file, const NamedKeys& keys)
{
    m_in.close();
    m_in.clear();
    m_in.open(file, std::ios::binary);
    std::vector<uint8_t> h(0x90);
    std::error_code ec;
    const uint64_t whole = std::filesystem::file_size(file, ec);
    if (ec || !m_in.read((char*)h.data(), (std::streamsize)h.size()) || !Is(h)) return Ps3PackageOpen::Damaged;
    m_data = Be64(&h[0x20]), m_size = Be64(&h[0x28]);
    const uint32_t count = Be32(&h[0x14]);
    if (m_data < 0x90 || !Within(m_data, m_size, whole) || !count || count > kMostFiles || (uint64_t)count * kRow > m_size) return Ps3PackageOpen::Damaged;
    m_locked = NeedsKey(h);
    if (m_locked)
    {
        if (!PlayerKey_Supported()) return Ps3PackageOpen::NotSupported;
        const auto k = keys.find(kPs3PackageKey);
        if (k == keys.end() || k->second.size() != sizeof(m_key)) return Ps3PackageOpen::MissingValue;
        std::memcpy(m_key, k->second.data(), sizeof(m_key));
    }
    const size_t places[2] = { m_locked ? size_t(0x70) : size_t(0x60), m_locked ? size_t(0x60) : size_t(0x80) };
    for (const size_t at : places)
    {
        std::memcpy(m_start, &h[at], 16);
        if (List(count)) return Ps3PackageOpen::Ok;
    }
    m_files.clear();
    return m_locked ? Ps3PackageOpen::WrongValue : Ps3PackageOpen::Damaged;
}

bool Ps3Package::Read(const Ps3PackageFile& f, const std::function<bool(const uint8_t*, size_t)>& write)
{
    std::vector<uint8_t> piece((size_t)std::min<uint64_t>(f.size, 1u << 20));
    for (uint64_t at = 0; at < f.size;)
    {
        const size_t n = (size_t)std::min<uint64_t>(piece.size(), f.size - at);
        if (!ReadAt(f.at + at, piece.data(), n) || !write(piece.data(), n)) return false;
        at += n;
    }
    return true;
}
