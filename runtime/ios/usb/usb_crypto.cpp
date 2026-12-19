// SPDX-License-Identifier: GPL-3.0-or-later
// usb_compat.h's files, random bytes and hashes for the emulated figures (Skylanders and Disney
// Infinity figure files are AES-128 encrypted with keys made from MD5 / SHA-1 hashes): MD5 and
// SHA-1 from platform/md5.h and platform/sha1.h, and a small self-contained AES (FIPS-197).
#include "usb_compat.h"
#include "../../platform/md5.h"
#include "../../platform/sha1.h"

#include <algorithm>
#include <cstdio>
#include <random>

// ---------------------------------------------------------------- files

namespace File
{
IOFile::IOFile(const std::string& path, const char* mode)
{
#ifdef _WIN32
    // (UTF-8 path names)
    std::wstring w;
    for (size_t i = 0; i < path.size();)
    {
        unsigned c = (unsigned char)path[i++];
        int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (extra) c &= 0x3F >> extra;
        while (extra-- > 0 && i < path.size()) c = (c << 6) | ((unsigned char)path[i++] & 0x3F);
        if (c >= 0x10000)
        {
            c -= 0x10000;
            w += (wchar_t)(0xD800 + (c >> 10));
            w += (wchar_t)(0xDC00 + (c & 0x3FF));
        }
        else
            w += (wchar_t)c;
    }
    std::wstring m(mode, mode + strlen(mode));
    m_file = _wfopen(w.c_str(), m.c_str());
#else
    m_file = fopen(path.c_str(), mode);
#endif
}

IOFile::~IOFile() { Close(); }

IOFile& IOFile::operator=(IOFile&& o) noexcept
{
    if (this != &o)
    {
        Close();
        m_file = o.m_file;
        o.m_file = nullptr;
    }
    return *this;
}

bool IOFile::Close()
{
    if (!m_file) return false;
    fclose((FILE*)m_file);
    m_file = nullptr;
    return true;
}

bool IOFile::ReadBytes(void* data, size_t n) { return m_file && fread(data, 1, n, (FILE*)m_file) == n; }
bool IOFile::WriteBytes(const void* data, size_t n) { return m_file && fwrite(data, 1, n, (FILE*)m_file) == n; }
bool IOFile::Flush() { return m_file && fflush((FILE*)m_file) == 0; }

bool IOFile::Seek(s64 off, SeekOrigin origin)
{
    if (!m_file) return false;
    const int whence = origin == SeekOrigin::Begin ? SEEK_SET : origin == SeekOrigin::Current ? SEEK_CUR : SEEK_END;
#ifdef _WIN32
    return _fseeki64((FILE*)m_file, off, whence) == 0;
#else
    return fseeko((FILE*)m_file, (off_t)off, whence) == 0;
#endif
}

u64 IOFile::GetSize() const
{
    if (!m_file) return 0;
    FILE* f = (FILE*)m_file;
#ifdef _WIN32
    const s64 pos = _ftelli64(f);
    _fseeki64(f, 0, SEEK_END);
    const s64 size = _ftelli64(f);
    _fseeki64(f, pos, SEEK_SET);
#else
    const off_t pos = ftello(f);
    fseeko(f, 0, SEEK_END);
    const off_t size = ftello(f);
    fseeko(f, pos, SEEK_SET);
#endif
    return size < 0 ? 0 : (u64)size;
}
}   // namespace File

namespace Common
{
// ---------------------------------------------------------------- random bytes

void Random::Generate(void* data, size_t size)
{
    static std::random_device rd;
    u8* p = (u8*)data;
    for (size_t i = 0; i < size; i++) p[i] = (u8)rd();
}

// ---------------------------------------------------------------- MD5

// (platform/md5.h: CNG on Windows, rcheevos' md5.c elsewhere)
void ComputeMD5(const u8* data, size_t size, u8* out)
{
    // (CNG can fail: leave zeros rather than whatever was in out)
    if (!Md5_Hash(data, size, out)) std::fill(out, out + 16, (u8)0);
}

// ---------------------------------------------------------------- SHA-1

SHA1::Digest SHA1::CalculateDigest(const u8* data, size_t size)
{
    Sha1 s;
    s.Update(data, size);
    Digest d{};
    s.Final(d.data());
    return d;
}

// ---------------------------------------------------------------- AES-128 (FIPS-197)

namespace
{
const u8 kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59,
    0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1,
    0x71, 0xd8, 0x31, 0x15, 0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83,
    0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
    0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf, 0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c,
    0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73, 0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee,
    0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08, 0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6,
    0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9,
    0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf, 0x8c, 0xa1,
    0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};
u8 kInvSbox[256];
const bool kInvReady = [] {
    for (int i = 0; i < 256; i++) kInvSbox[kSbox[i]] = (u8)i;
    return true;
}();

u8 Xtime(u8 x) { return (u8)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }
u8 Mul(u8 x, u8 y)
{
    u8 r = 0;
    while (y)
    {
        if (y & 1) r ^= x;
        x = Xtime(x);
        y >>= 1;
    }
    return r;
}

void AddRoundKey(u8* s, const u8* k) { for (int i = 0; i < 16; i++) s[i] ^= k[i]; }

void EncryptBlock(const u8* rk, const u8* in, u8* out)
{
    u8 s[16];
    std::memcpy(s, in, 16);
    AddRoundKey(s, rk);
    for (int round = 1; round <= 10; round++)
    {
        for (u8& b : s) b = kSbox[b];   // SubBytes
        u8 t[16];                       // ShiftRows (the state is column-major)
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++) t[c * 4 + r] = s[((c + r) % 4) * 4 + r];
        std::memcpy(s, t, 16);
        if (round != 10)                // MixColumns
            for (int c = 0; c < 4; c++)
            {
                u8* col = s + c * 4;
                const u8 a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = (u8)(Xtime(a0) ^ (Xtime(a1) ^ a1) ^ a2 ^ a3);
                col[1] = (u8)(a0 ^ Xtime(a1) ^ (Xtime(a2) ^ a2) ^ a3);
                col[2] = (u8)(a0 ^ a1 ^ Xtime(a2) ^ (Xtime(a3) ^ a3));
                col[3] = (u8)((Xtime(a0) ^ a0) ^ a1 ^ a2 ^ Xtime(a3));
            }
        AddRoundKey(s, rk + round * 16);
    }
    std::memcpy(out, s, 16);
}

void DecryptBlock(const u8* rk, const u8* in, u8* out)
{
    u8 s[16];
    std::memcpy(s, in, 16);
    AddRoundKey(s, rk + 160);
    for (int round = 9; round >= 0; round--)
    {
        u8 t[16];   // InvShiftRows
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++) t[((c + r) % 4) * 4 + r] = s[c * 4 + r];
        std::memcpy(s, t, 16);
        for (u8& b : s) b = kInvSbox[b];   // InvSubBytes
        AddRoundKey(s, rk + round * 16);
        if (round != 0)                    // InvMixColumns
            for (int c = 0; c < 4; c++)
            {
                u8* col = s + c * 4;
                const u8 a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = (u8)(Mul(a0, 14) ^ Mul(a1, 11) ^ Mul(a2, 13) ^ Mul(a3, 9));
                col[1] = (u8)(Mul(a0, 9) ^ Mul(a1, 14) ^ Mul(a2, 11) ^ Mul(a3, 13));
                col[2] = (u8)(Mul(a0, 13) ^ Mul(a1, 9) ^ Mul(a2, 14) ^ Mul(a3, 11));
                col[3] = (u8)(Mul(a0, 11) ^ Mul(a1, 13) ^ Mul(a2, 9) ^ Mul(a3, 14));
            }
    }
    std::memcpy(out, s, 16);
}
}   // namespace

AES::Context::Context(const u8* key, bool encrypt) : m_encrypt(encrypt)
{
    // the key schedule: 11 round keys of 16 bytes
    (void)kInvReady;
    std::memcpy(m_roundKeys, key, 16);
    u8 rcon = 1;
    for (int i = 16; i < 176; i += 4)
    {
        u8 t[4] = { m_roundKeys[i - 4], m_roundKeys[i - 3], m_roundKeys[i - 2], m_roundKeys[i - 1] };
        if (i % 16 == 0)
        {
            const u8 first = t[0];
            t[0] = (u8)(kSbox[t[1]] ^ rcon);
            t[1] = kSbox[t[2]];
            t[2] = kSbox[t[3]];
            t[3] = kSbox[first];
            rcon = Xtime(rcon);
        }
        for (int j = 0; j < 4; j++) m_roundKeys[i + j] = (u8)(m_roundKeys[i - 16 + j] ^ t[j]);
    }
}

bool AES::Context::CryptIvZero(const u8* src, u8* dst, size_t size) const
{
    if (size % 16) return false;
    u8 iv[16] = {};
    for (size_t off = 0; off < size; off += 16)
    {
        u8 block[16];
        if (m_encrypt)
        {
            for (int i = 0; i < 16; i++) block[i] = (u8)(src[off + i] ^ iv[i]);
            EncryptBlock(m_roundKeys, block, dst + off);
            std::memcpy(iv, dst + off, 16);
        }
        else
        {
            u8 next[16];
            std::memcpy(next, src + off, 16);
            DecryptBlock(m_roundKeys, next, block);
            for (int i = 0; i < 16; i++) dst[off + i] = (u8)(block[i] ^ iv[i]);
            std::memcpy(iv, next, 16);
        }
    }
    return true;
}
}   // namespace Common
