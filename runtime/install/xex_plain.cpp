// SPDX-License-Identifier: GPL-3.0-or-later
// XEX2, as far as it is needed here (big-endian; from ReXGlue's src/filesystem/xex.cpp, BSD-3-Clause,
// and the public descriptions of the format): "XEX2"; the header's size at 0x08; the security
// info's offset at 0x10; the count of optional headers at 0x14 and from 0x18 their (key, value)
// pairs. Key 0x3FF is the file format: its size, the encryption type (u16: 0 none, 1 normal), the
// compression type (u16: 0 none, 1 basic, 2 normal) and the compression's own data. The image
// follows the header: one AES-128-CBC stream from a zero IV under the image's own key, which is
// stored in the security info at +0x150, encrypted with the console's key.
#include "xex_plain.h"

#include "../platform/sha1.h"
#include "player_key.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>

namespace fs = std::filesystem;

namespace
{
constexpr uint32_t kFileFormat = 0x000003FF;
constexpr size_t kMaxHeader = 1 << 20;

uint32_t Be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint16_t Be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

// The offset of the file format header, or 0
size_t FormatOffset(const uint8_t* d, size_t size)
{
    if (size < 0x18 || memcmp(d, "XEX2", 4) != 0) return 0;
    const uint32_t count = Be32(d + 0x14);
    for (uint32_t i = 0; i < count && 0x18 + (size_t)i * 8 + 8 <= size; i++)
    {
        const uint8_t* kv = d + 0x18 + (size_t)i * 8;
        if (Be32(kv) != kFileFormat) continue;
        const uint32_t at = Be32(kv + 4);
        return at >= 0x18 && (size_t)at + 8 <= size ? at : 0;
    }
    return 0;
}

#if RECOMP_PLAYER_KEYS
// ---- AES-128 decryption (FIPS-197), with one table for InvSubBytes + InvMixColumns: an
// executable is tens of MB, which byte by byte (ios/usb/usb_crypto.cpp, for 1 KB figures) is slow
uint8_t Times2(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }
uint8_t Mul(uint8_t x, uint8_t y)
{
    uint8_t r = 0;
    for (; y; y >>= 1, x = Times2(x))
        if (y & 1) r ^= x;
    return r;
}

struct AesTables
{
    std::array<uint8_t, 256> sbox{}, inv{};
    std::array<uint32_t, 256> mix{};   // InvMixColumns of inv[x] in a column's first row (row 0 in the top byte)
    AesTables()
    {
        // the S-box: the inverse in GF(2^8), then the affine map (3 generates the field)
        uint8_t p = 1, q = 1;
        do
        {
            p = (uint8_t)(p ^ Times2(p));   // p * 3
            q ^= (uint8_t)(q << 1);         // q / 3
            q ^= (uint8_t)(q << 2);
            q ^= (uint8_t)(q << 4);
            if (q & 0x80) q ^= 0x09;
            auto rot = [&](int n) { return (uint8_t)(q << n | q >> (8 - n)); };
            sbox[p] = (uint8_t)(q ^ rot(1) ^ rot(2) ^ rot(3) ^ rot(4) ^ 0x63);
        } while (p != 1);
        sbox[0] = 0x63;
        for (int i = 0; i < 256; i++) inv[sbox[i]] = (uint8_t)i;
        for (int i = 0; i < 256; i++)
            mix[i] = (uint32_t)Mul(inv[i], 14) << 24 | (uint32_t)Mul(inv[i], 9) << 16 | (uint32_t)Mul(inv[i], 13) << 8 | Mul(inv[i], 11);
    }
};

class AesDecrypt
{
public:
    explicit AesDecrypt(const uint8_t key[16])
    {
        // the key schedule; the middle round keys through InvMixColumns, as the table's rounds want
        const AesTables& t = Tables();
        uint8_t w[176];
        memcpy(w, key, 16);
        uint8_t rcon = 1;
        for (int i = 16; i < 176; i += 4)
        {
            uint8_t b[4] = { w[i - 4], w[i - 3], w[i - 2], w[i - 1] };
            if (i % 16 == 0)
            {
                const uint8_t first = b[0];
                b[0] = (uint8_t)(t.sbox[b[1]] ^ rcon);
                b[1] = t.sbox[b[2]];
                b[2] = t.sbox[b[3]];
                b[3] = t.sbox[first];
                rcon = Times2(rcon);
            }
            for (int j = 0; j < 4; j++) w[i + j] = (uint8_t)(w[i - 16 + j] ^ b[j]);
        }
        for (int i = 0; i < 44; i++)
        {
            const uint8_t* c = w + i * 4;
            rk_[i] = i < 4 || i >= 40 ? Be32(c)
                                      : t.mix[t.sbox[c[0]]] ^ Rot(t.mix[t.sbox[c[1]]], 8) ^ Rot(t.mix[t.sbox[c[2]]], 16) ^
                                            Rot(t.mix[t.sbox[c[3]]], 24);
        }
        PlayerKey_Wipe(w, sizeof(w));
    }
    ~AesDecrypt() { PlayerKey_Wipe(rk_, sizeof(rk_)); }
    // CBC from a zero IV, in place; size: a multiple of 16
    void Cbc(uint8_t* data, size_t size) const
    {
        uint8_t iv[16] = {}, next[16];
        for (size_t off = 0; off + 16 <= size; off += 16)
        {
            memcpy(next, data + off, 16);
            Block(data + off);
            for (int i = 0; i < 16; i++) data[off + i] ^= iv[i];
            memcpy(iv, next, 16);
        }
    }

private:
    static uint32_t Rot(uint32_t x, int n) { return x >> n | x << (32 - n); }
    static const AesTables& Tables()
    {
        static const AesTables t;
        return t;
    }
    void Block(uint8_t* p) const
    {
        const AesTables& t = Tables();
        uint32_t s[4], n[4];
        for (int c = 0; c < 4; c++) s[c] = Be32(p + 4 * c) ^ rk_[40 + c];
        for (int round = 9; round > 0; round--)
        {
            // (InvShiftRows: row r of column c comes from column c - r)
            for (int c = 0; c < 4; c++)
                n[c] = t.mix[s[c] >> 24] ^ Rot(t.mix[s[(c + 3) & 3] >> 16 & 0xFF], 8) ^ Rot(t.mix[s[(c + 2) & 3] >> 8 & 0xFF], 16) ^
                       Rot(t.mix[s[(c + 1) & 3] & 0xFF], 24) ^ rk_[round * 4 + c];
            memcpy(s, n, 16);
        }
        for (int c = 0; c < 4; c++)
        {
            const uint32_t v = ((uint32_t)t.inv[s[c] >> 24] << 24 | (uint32_t)t.inv[s[(c + 3) & 3] >> 16 & 0xFF] << 16 |
                                (uint32_t)t.inv[s[(c + 2) & 3] >> 8 & 0xFF] << 8 | t.inv[s[(c + 1) & 3] & 0xFF]) ^
                               rk_[c];
            for (int r = 0; r < 4; r++) p[4 * c + r] = (uint8_t)(v >> (24 - 8 * r));
        }
    }
    uint32_t rk_[44];
};
#endif

bool ReadAll(const fs::path& p, std::vector<uint8_t>& out, size_t limit)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    if (size < 0) return false;
    f.seekg(0);
    out.resize(std::min<size_t>((size_t)size, limit));
    return out.empty() || (bool)f.read((char*)out.data(), (std::streamsize)out.size());
}

std::string Utf8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

bool IsModuleName(const fs::path& p)
{
    std::string e = Utf8(p.extension());
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return (char)tolower(c); });
    return e == ".xex" || e == ".dll";
}
}   // namespace

bool Xex_IsEncrypted(const uint8_t* header, size_t size)
{
    const size_t at = FormatOffset(header, size);
    return at && Be16(header + at + 4) != 0;
}

bool Xex_IsEncryptedFile(const fs::path& file)
{
    std::vector<uint8_t> h;
    return ReadAll(file, h, kMaxHeader) && Xex_IsEncrypted(h.data(), h.size());
}

bool Xex_Decrypt(std::vector<uint8_t>& data, const KeyBytes& key, std::string& error)
{
#if !RECOMP_PLAYER_KEYS
    (void)data;
    (void)key;
    error = Xex_KeyNeeded();
    return false;
#else
    const char* const unreadable = "the game's program can't be read";
    const size_t format = FormatOffset(data.data(), data.size());
    if (!format || Be16(&data[format + 4]) != 1 || key.size() != 16)
    {
        error = unreadable;
        return false;
    }
    const uint64_t header = Be32(&data[0x08]), security = Be32(&data[0x10]);
    if (header > data.size() || security + 0x160 > header || format + 0x24 > header)
    {
        error = unreadable;
        return false;
    }
    uint8_t imageKey[16];
    memcpy(imageKey, &data[security + 0x150], 16);
    AesDecrypt(key.data()).Cbc(imageKey, 16);
    std::vector<uint8_t> image(data.begin() + (ptrdiff_t)header, data.end());
    AesDecrypt(imageKey).Cbc(image.data(), image.size() / 16 * 16);
    PlayerKey_Wipe(imageKey, sizeof(imageKey));
    // was it the right key? A compressed image's first block carries its SHA-1 in the header; any
    // other starts as every Windows program does
    bool good;
    if (Be16(&data[format + 6]) == 2)
    {
        const uint32_t block = Be32(&data[format + 0x0C]);
        uint8_t digest[20];
        good = block && block <= image.size() && Sha1_Hash(image.data(), block, digest) &&
               memcmp(digest, &data[format + 0x10], 20) == 0;
    }
    else good = image.size() >= 2 && image[0] == 'M' && image[1] == 'Z';
    if (!good)
    {
        error = unreadable;
        return false;
    }
    std::copy(image.begin(), image.end(), data.begin() + (ptrdiff_t)header);
    data[format + 4] = data[format + 5] = 0;   // encryption type: none
    return true;
#endif
}

namespace
{
enum class Stored { Done, Unreadable, Failed };

// The encrypted executables in a game's install, default.xex among them
std::vector<fs::path> EncryptedModules(const fs::path& install)
{
    std::vector<fs::path> modules;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(install, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code entry;
        if (it->is_regular_file(entry) && IsModuleName(it->path()) && Xex_IsEncryptedFile(it->path())) modules.push_back(it->path());
    }
    return modules;
}

void NoteEncrypted(std::string* note, const fs::path& install, const fs::path& module, const std::string& why)
{
    if (note) *note += (note->empty() ? "" : "; ") + Utf8(module.lexically_relative(install)) + " stays encrypted: " + why;
}

// One encrypted executable stored decrypted: written beside the old file, then in its place
Stored StoreDecrypted(const fs::path& p, const KeyBytes& key, std::string& error)
{
    std::vector<uint8_t> data;
    if (!ReadAll(p, data, SIZE_MAX))
    {
        error = "cannot read " + Utf8(p);
        return Stored::Failed;
    }
    if (!Xex_Decrypt(data, key, error)) return Stored::Unreadable;
    std::error_code ec;
    fs::path part = p;
    part += ".partial";
    std::ofstream f(part, std::ios::binary | std::ios::trunc);
    f.write((const char*)data.data(), (std::streamsize)data.size());
    f.close();
    if (f) fs::rename(part, p, ec);
    if (!f || ec)
    {
        error = "cannot write " + Utf8(p) + (ec ? ": " + ec.message() : std::string(" (disk full?)"));
        if (fs::is_regular_file(part, ec)) fs::remove(part, ec);
        return Stored::Failed;
    }
    return Stored::Done;
}
}   // namespace

bool Xex_DecryptInstall(const fs::path& install, const KeyBytes& key, std::string& error, std::string* note)
{
    // the game's program: without it there is no game
    std::error_code ec;
    const fs::path exe = install / "default.xex";
    if (fs::is_regular_file(exe, ec) && Xex_IsEncryptedFile(exe) && StoreDecrypted(exe, key, error) != Stored::Done) return false;
    // its other modules: one the key doesn't fit (a leftover tool, another console's test program)
    // is left as it is, and doesn't keep the game from being installed or played
    for (const fs::path& p : EncryptedModules(install))
    {
        std::string why;
        if (StoreDecrypted(p, key, why) != Stored::Done) NoteEncrypted(note, install, p, why);
    }
    return true;
}

std::string Xex_KeyNeeded()
{
    return PlayerKey_NeededError(PlayerKey::Xbox360, "This game's program");
}

bool Xex_PrepareInstall(const fs::path& install, std::string& error, std::string* note)
{
    const fs::path exe = install / "default.xex";
    std::error_code ec;
    if (!fs::is_regular_file(exe, ec)) return true;   // another console's game
    const bool encrypted = Xex_IsEncryptedFile(exe);
    KeyBytes key;
    if (!PlayerKey_Load(PlayerKey::Xbox360, key))
    {
        if (encrypted) error = Xex_KeyNeeded();
        else if (note)   // (it plays, but the game may miss that module: said in the log)
            for (const fs::path& p : EncryptedModules(install)) NoteEncrypted(note, install, p, "there is no key for it");
        return !encrypted;
    }
    // (a program that isn't encrypted is ready; with a key there, its other modules are looked at too)
    const bool ready = Xex_DecryptInstall(install, key, error, note);
    PlayerKey_Wipe(key.data(), key.size());
    return ready;
}
